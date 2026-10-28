// SPDX-License-Identifier: MIT
// snd_core (AX) HLE — silent bring-up implementation.
//
// No samples are mixed yet. What the game needs from AX before audio output
// exists is the *frame clock*: nw::snd queues driver commands from game
// threads and its driver consumes them inside the AX frame callback, which
// Cafe raises every 3 ms (144 samples at 48 kHz). Without that clock the
// command buffer fills up (~20 s in) and nw::snd dereferences a failed
// allocation. Here a host thread calls the registered app frame callbacks on
// a private guest stack, like Cafe's audio interrupt context.
//
// Voices are handed out from a pool of 96 zeroed AXVoice structs in guest
// memory; their parameters are accepted and ignored until the mixer lands
// (plan: AX voice mixer -> audren, docs/architecture.md section 5).
#include "common/log.h"
#include "os/coreinit/os_thread.h"
#include "os/hle/hle.h"
#include "os/memory/guest_memory.h"

#include <switch.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <vector>

namespace splatnx::audio {

namespace {

constexpr uint64_t kFrameNs = 3'000'000;          // one AX frame
constexpr uint32_t kSamplesPerFrame = 144;        // 48 kHz * 3 ms
constexpr uint32_t kMaxVoices = 96;
constexpr uint32_t kVoiceSize = 0x80;             // sizeof(AXVoice) = 0x74, rounded
constexpr uint32_t kCallbackStackSize = 0x10000;

struct AxState {
    std::mutex mutex;
    std::vector<uint32_t> app_callbacks;          // AXRegisterAppFrameCallback
    uint32_t final_mix_callback[3] = {};          // per device (TV, DRC, RMT) — stored only
    uint32_t aux_callback[3][4][3] = {}, aux_user[3][4][3] = {};
    uint32_t voices = 0;                          // guest array of kMaxVoices AXVoice
    bool voice_used[kMaxVoices] = {};
    std::atomic<bool> running{false};
    std::atomic<uint64_t> frames{0};
    ::Thread thread{};
    uint32_t stack_top = 0;
};

AxState& Ax() {
    static AxState s;
    return s;
}

void FrameThread(void*) {
    auto& ax = Ax();
    GuestCPU cpu;
    uint64_t next = armTicksToNs(armGetSystemTick());
    while (ax.running.load()) {
        next += kFrameNs;
        const uint64_t now = armTicksToNs(armGetSystemTick());
        if (next > now) svcSleepThread(int64_t(next - now));
        else if (now - next > 20 * kFrameNs) next = now;   // fell far behind: don't burst
        ax.frames.fetch_add(1, std::memory_order_relaxed);

        uint32_t callbacks[16];
        size_t n;
        {
            std::lock_guard lock(ax.mutex);
            n = std::min<size_t>(ax.app_callbacks.size(), std::size(callbacks));
            std::copy_n(ax.app_callbacks.begin(), n, callbacks);
        }
        for (size_t i = 0; i < n; ++i) {
            os::PrepareCallbackCPU(cpu, ax.stack_top);
            hle::CallGuest(&cpu, callbacks[i]);
        }
    }
}

void StartFrameThread() {
    auto& ax = Ax();
    if (ax.running.exchange(true)) return;
    ax.stack_top = os::Mem().RuntimeAlloc(kCallbackStackSize, 16) + kCallbackStackSize;
    ax.voices = os::Mem().RuntimeAlloc(kMaxVoices * kVoiceSize, 16);
    if (ax.voices) std::memset(os::Mem().Ptr<uint8_t>(ax.voices), 0, kMaxVoices * kVoiceSize);
    // Above every guest thread (Cafe raises AX frames from an interrupt).
    if (R_FAILED(threadCreate(&ax.thread, FrameThread, nullptr, nullptr, os::kHostStackSize, 0x21, -2)) ||
        R_FAILED(threadStart(&ax.thread))) {
        SNX_ERROR("ax", "frame thread failed to start");
        ax.running = false;
        return;
    }
    SNX_INFO("ax", "AX started: silent, %u samples per 3 ms frame", kSamplesPerFrame);
}

} // namespace

// --- Init / frame callbacks ------------------------------------------------------
SNX_HLE("snd_core", AXInit) { StartFrameThread(); }
SNX_HLE("snd_core", AXInitWithParams) { StartFrameThread(); }
SNX_HLE("snd_core", AXIsInit) { hle::Return(cpu, Ax().running ? 1 : 0); }
SNX_HLE("snd_core", AXQuit) {
    auto& ax = Ax();
    if (!ax.running.exchange(false)) return;
    threadWaitForExit(&ax.thread);
    threadClose(&ax.thread);
}
SNX_HLE("snd_core", AXInitProfile) {}
SNX_HLE("snd_core", AXGetSwapProfile) { hle::Return(cpu, 0); }
SNX_HLE("snd_core", AXGetDspLoad) { hle::Return(cpu, 0); }
SNX_HLE("snd_core", AXUserIsProtected) { hle::Return(cpu, 0); }
SNX_HLE("snd_core", AXGetInputSamplesPerFrame) { hle::Return(cpu, kSamplesPerFrame); }
SNX_HLE("snd_core", AXGetInputSamplesPerSec) { hle::Return(cpu, 48000); }

// AXResult AXRegisterAppFrameCallback(void (*)(void))
SNX_HLE("snd_core", AXRegisterAppFrameCallback) {
    auto& ax = Ax();
    std::lock_guard lock(ax.mutex);
    const uint32_t cb = hle::ArgU32(cpu, 0);
    if (cb && std::find(ax.app_callbacks.begin(), ax.app_callbacks.end(), cb) == ax.app_callbacks.end())
        ax.app_callbacks.push_back(cb);
    hle::Return(cpu, 0);
}
SNX_HLE("snd_core", AXDeregisterAppFrameCallback) {
    auto& ax = Ax();
    std::lock_guard lock(ax.mutex);
    std::erase(ax.app_callbacks, hle::ArgU32(cpu, 0));
    hle::Return(cpu, 0);
}

// Final-mix and aux callbacks process sample buffers; there are none yet, so
// they are only stored and reported back.
// AXResult AXRegisterDeviceFinalMixCallback(AXDeviceType, AXDeviceFinalMixCallback)
SNX_HLE("snd_core", AXRegisterDeviceFinalMixCallback) {
    const uint32_t device = hle::ArgU32(cpu, 0);
    if (device < 3) Ax().final_mix_callback[device] = hle::ArgU32(cpu, 1);
    hle::Return(cpu, 0);
}
SNX_HLE("snd_core", AXGetDeviceFinalMixCallback) {
    const uint32_t device = hle::ArgU32(cpu, 0);
    if (hle::ArgU32(cpu, 1)) os::Mem().Write<uint32_t>(hle::ArgU32(cpu, 1), device < 3 ? Ax().final_mix_callback[device] : 0);
    hle::Return(cpu, 0);
}
// AXResult AXRegisterAuxCallback(device, deviceId, auxId, AXAuxCallback, void* user)
SNX_HLE("snd_core", AXRegisterAuxCallback) {
    const uint32_t d = hle::ArgU32(cpu, 0), id = hle::ArgU32(cpu, 1), aux = hle::ArgU32(cpu, 2);
    if (d < 3 && id < 4 && aux < 3) {
        Ax().aux_callback[d][id][aux] = hle::ArgU32(cpu, 3);
        Ax().aux_user[d][id][aux] = hle::ArgU32(cpu, 4);
    }
    hle::Return(cpu, 0);
}
// AXResult AXGetAuxCallback(device, deviceId, auxId, AXAuxCallback* out, void** user)
SNX_HLE("snd_core", AXGetAuxCallback) {
    const uint32_t d = hle::ArgU32(cpu, 0), id = hle::ArgU32(cpu, 1), aux = hle::ArgU32(cpu, 2);
    const bool ok = d < 3 && id < 4 && aux < 3;
    if (hle::ArgU32(cpu, 3)) os::Mem().Write<uint32_t>(hle::ArgU32(cpu, 3), ok ? Ax().aux_callback[d][id][aux] : 0);
    if (hle::ArgU32(cpu, 4)) os::Mem().Write<uint32_t>(hle::ArgU32(cpu, 4), ok ? Ax().aux_user[d][id][aux] : 0);
    hle::Return(cpu, 0);
}
SNX_HLE("snd_core", AXRegisterExceedCallback) { hle::Return(cpu, 0); }

// AXResult AXGetDeviceMode(AXDeviceType, AXDeviceMode* out)
SNX_HLE("snd_core", AXGetDeviceMode) {
    if (hle::ArgU32(cpu, 1)) os::Mem().Write<uint32_t>(hle::ArgU32(cpu, 1), 0);
    hle::Return(cpu, 0);
}

// --- Voices -------------------------------------------------------------------------
// AXVoice* AXAcquireVoiceEx(uint32 priority, AXVoiceCallbackEx, void* user)
SNX_HLE("snd_core", AXAcquireVoiceEx) {
    auto& ax = Ax();
    std::lock_guard lock(ax.mutex);
    for (uint32_t i = 0; ax.voices && i < kMaxVoices; ++i) {
        if (ax.voice_used[i]) continue;
        ax.voice_used[i] = true;
        const uint32_t v = ax.voices + i * kVoiceSize;
        std::memset(os::Mem().Ptr<uint8_t>(v), 0, kVoiceSize);
        os::Mem().Write<uint32_t>(v + 0x00, i);                       // index
        os::Mem().Write<uint32_t>(v + 0x1C, hle::ArgU32(cpu, 0));     // priority
        hle::Return(cpu, v);
        return;
    }
    hle::Return(cpu, 0);   // no free voice: nw::snd drops the sound
}
SNX_HLE("snd_core", AXFreeVoice) {
    auto& ax = Ax();
    std::lock_guard lock(ax.mutex);
    const uint32_t v = hle::ArgU32(cpu, 0);
    if (ax.voices && v >= ax.voices && v < ax.voices + kMaxVoices * kVoiceSize)
        ax.voice_used[(v - ax.voices) / kVoiceSize] = false;
}
SNX_HLE("snd_core", AXGetNumVoices) {
    auto& ax = Ax();
    std::lock_guard lock(ax.mutex);
    hle::Return(cpu, uint32_t(std::count(std::begin(ax.voice_used), std::end(ax.voice_used), true)));
}
SNX_HLE("snd_core", AXGetDroppedVoiceCount) { hle::Return(cpu, 0); }
// void AXSetVoiceState(AXVoice*, AXVoiceState) — kept in the struct (offset 4)
SNX_HLE("snd_core", AXSetVoiceState) {
    if (hle::ArgU32(cpu, 0)) os::Mem().Write<uint32_t>(hle::ArgU32(cpu, 0) + 4, hle::ArgU32(cpu, 1));
}
SNX_HLE("snd_core", AXGetVoiceLoopCount) { hle::Return(cpu, 0); }
SNX_HLE("snd_core", AXGetVoiceCurrentOffsetEx) { hle::Return(cpu, 0); }

// Remote (Wii Remote speaker) output: never any samples.
SNX_HLE("snd_core", AXRmtGetSamplesLeft) { hle::Return(cpu, 0); }
SNX_HLE("snd_core", AXRmtGetSamples) { hle::Return(cpu, 0); }
SNX_HLE("snd_core", AXRmtAdvancePtr) { hle::Return(cpu, 0); }

// Voice/mixer parameters: accepted and ignored until the mixer exists.
namespace {
void AxIgnore(GuestCPU* cpu) { hle::Return(cpu, 0); }
const hle::AutoRegister kAxIgnored[] = {
    {"snd_core", "AXSetVoiceSrc", AxIgnore},          {"snd_core", "AXSetVoiceSrcRatio", AxIgnore},
    {"snd_core", "AXSetVoiceSrcType", AxIgnore},      {"snd_core", "AXSetVoiceOffsets", AxIgnore},
    {"snd_core", "AXGetVoiceOffsets", AxIgnore},      {"snd_core", "AXSetVoiceEndOffsetEx", AxIgnore},
    {"snd_core", "AXSetVoiceLoopOffsetEx", AxIgnore}, {"snd_core", "AXSetVoiceLoop", AxIgnore},
    {"snd_core", "AXSetVoiceAdpcm", AxIgnore},        {"snd_core", "AXSetVoiceAdpcmLoop", AxIgnore},
    {"snd_core", "AXSetVoiceType", AxIgnore},         {"snd_core", "AXSetVoiceVe", AxIgnore},
    {"snd_core", "AXSetVoiceDeviceMix", AxIgnore},    {"snd_core", "AXSetVoicePriority", AxIgnore},
    {"snd_core", "AXSetVoiceMixerSelect", AxIgnore},  {"snd_core", "AXSetVoiceLpf", AxIgnore},
    {"snd_core", "AXSetVoiceLpfCoefs", AxIgnore},     {"snd_core", "AXSetVoiceBiquad", AxIgnore},
    {"snd_core", "AXSetVoiceBiquadCoefs", AxIgnore},  {"snd_core", "AXSetVoiceRmtOn", AxIgnore},
    {"snd_core", "AXSetVoiceRmtIIR", AxIgnore},       {"snd_core", "AXSetVoiceRmtIIRCoefs", AxIgnore},
    {"snd_core", "AXComputeLpfCoefs", AxIgnore},      {"snd_core", "AXSetAuxReturnVolume", AxIgnore},
    {"snd_core", "AXSetDefaultMixerSelect", AxIgnore}, {"snd_core", "AXSetDeviceLinearUpsampler", AxIgnore},
    {"snd_core", "AXSetDeviceCompressor", AxIgnore},  {"snd_core", "AXSetDRCVSMode", AxIgnore},
    {"snd_core", "AXSetDRCVSLC", AxIgnore},           {"snd_core", "AXSetDRCVSSpeakerPosition", AxIgnore},
    {"snd_core", "AXSetDRCVSSurroundDepth", AxIgnore}, {"snd_core", "AXSetDRCVSDownmixBalance", AxIgnore},
    {"snd_core", "AXSetDRCVSSurroundLevelGain", AxIgnore}, {"snd_core", "AXSetDRCVSOutputGain", AxIgnore},
    {"snd_core", "DRCVS_SetOutputMode", AxIgnore},    {"snd_core", "DRCVS_Process", AxIgnore},
    {"snd_core", "AXDecodeAdpcmData", AxIgnore},
};
} // namespace

} // namespace splatnx::audio
