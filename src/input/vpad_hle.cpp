// SPDX-License-Identifier: MIT
// vpad / vpadbase / padscore HLE: the game sees exactly one Wii U GamePad
// and no Wii Remotes / Pro Controllers (those go through padscore's KPAD,
// which reports "no controller", so Splatoon stays in GamePad mode).
#include "input/vpad_hle.h"

#include "common/log.h"
#include "input/vpad_types.h"
#include "os/hle/hle.h"
#include "os/memory/guest_memory.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>

namespace splatnx::input {

namespace {
std::mutex g_mutex;
VpadSample g_latest;
uint32_t g_prev_hold = 0;

uint16_t RawTp(float v, bool invert) {
    v = std::clamp(v, 0.0f, 1.0f);
    if (invert) v = 1.0f - v;
    return uint16_t(kTpRawMin + v * kTpRawRange);
}

void Store(VPADVec3& dst, const Vec3& v) {
    dst.x = v.x;
    dst.y = v.y;
    dst.z = v.z;
}
} // namespace

void PublishSample(const VpadSample& sample) {
    std::lock_guard lock(g_mutex);
    g_latest = sample;
}

// int32 VPADRead(VPADChan, VPADStatus* buffers, uint32 count, VPADReadError* error)
SNX_HLE("vpad", VPADRead) {
    const uint32_t chan = hle::ArgU32(cpu, 0);
    auto* out = hle::ArgPtr<VPADStatus>(cpu, 1);
    const uint32_t count = hle::ArgU32(cpu, 2);
    const uint32_t err_addr = hle::ArgU32(cpu, 3);
    if (chan != 0 || !out || count == 0) {
        if (err_addr) os::Mem().Write<int32_t>(err_addr, -2);   // VPAD_READ_INVALID_CONTROLLER
        hle::Return(cpu, 0);
        return;
    }

    VpadSample s;
    uint32_t prev;
    {
        std::lock_guard lock(g_mutex);
        s = g_latest;
        prev = g_prev_hold;
        g_prev_hold = s.hold;
    }

    std::memset(static_cast<void*>(out), 0, sizeof(VPADStatus));
    out->hold = s.hold;
    out->trigger = s.hold & ~prev;
    out->release = prev & ~s.hold;
    out->left_stick.x = s.left_stick.x;
    out->left_stick.y = s.left_stick.y;
    out->right_stick.x = s.right_stick.x;
    out->right_stick.y = s.right_stick.y;
    Store(out->acc, s.acc);
    out->acc_magnitude = std::sqrt(s.acc.x * s.acc.x + s.acc.y * s.acc.y + s.acc.z * s.acc.z);
    out->acc_vertical.x = s.acc.x;
    out->acc_vertical.y = s.acc.y;
    Store(out->gyro, s.gyro);
    Store(out->angle, s.angle);
    Store(out->dir_x, s.dir_x);
    Store(out->dir_y, s.dir_y);
    Store(out->dir_z, s.dir_z);

    VPADTouchData tp{};
    tp.touched = s.touch.touched ? 1 : 0;
    tp.validity = 0;
    if (s.touch.touched) {
        tp.x = RawTp(s.touch.x, false);
        tp.y = RawTp(s.touch.y, true);   // raw panel Y grows upwards
    }
    out->tp_normal = tp;
    out->tp_filtered1 = tp;
    out->tp_filtered2 = tp;
    out->battery = 6;          // full (charging) — avoids low-battery dialogs
    out->slide_volume = 0xFF;
    out->slide_volume_ex = 0xFF;

    if (err_addr) os::Mem().Write<int32_t>(err_addr, 0);   // VPAD_READ_SUCCESS
    hle::Return(cpu, 1);
}

// void VPADGetTPCalibratedPoint(VPADChan, VPADTouchData* calibrated, const VPADTouchData* raw)
SNX_HLE("vpad", VPADGetTPCalibratedPoint) {
    auto* out = hle::ArgPtr<VPADTouchData>(cpu, 1);
    const auto* in = hle::ArgPtr<const VPADTouchData>(cpu, 2);
    if (!out || !in) return;
    const float nx = (float(uint16_t(in->x)) - kTpRawMin) / kTpRawRange;
    const float ny = 1.0f - (float(uint16_t(in->y)) - kTpRawMin) / kTpRawRange;
    VPADTouchData r;
    r.x = uint16_t(std::clamp(nx, 0.0f, 1.0f) * (kTpCalibratedW - 1));
    r.y = uint16_t(std::clamp(ny, 0.0f, 1.0f) * (kTpCalibratedH - 1));
    r.touched = in->touched;
    r.validity = in->validity;
    *out = r;
}

// Gyro calibration knobs: the Switch IMU is already calibrated by the HID
// service, so these are accepted and ignored.
SNX_HLE("vpad", VPADEnableGyroDirRevise) {}
SNX_HLE("vpad", VPADDisableGyroDirRevise) {}
SNX_HLE("vpad", VPADSetGyroDirReviseBase) {}
SNX_HLE("vpad", VPADSetGyroDirReviseParam) {}
SNX_HLE("vpad", VPADSetGyroDirection) {}
SNX_HLE("vpad", VPADSetGyroZeroDriftMode) {}
SNX_HLE("vpad", VPADGetGyroZeroDriftMode) {
    if (hle::ArgU32(cpu, 1)) os::Mem().Write<uint32_t>(hle::ArgU32(cpu, 1), 0);
}
SNX_HLE("vpad", VPADSetStickOrigin) {}
// TODO: rumble — VPADControlMotor(chan, uint8* pattern, uint8 length) maps to
// hidSendVibrationValues on the active controller.
SNX_HLE("vpad", VPADControlMotor) { hle::Return(cpu, 0); }
SNX_HLE("vpad", VPADStopMotor) {}
SNX_HLE("vpadbase", VPADBASEGetHeadphoneStatus) { hle::Return(cpu, 0); }

// --- padscore: report no Wii Remote / Pro Controller --------------------------
SNX_HLE("padscore", WPADProbe) {
    if (hle::ArgU32(cpu, 1)) os::Mem().Write<uint32_t>(hle::ArgU32(cpu, 1), 0xFD);   // WPAD_EXT_NOT_FOUND
    hle::Return(cpu, uint32_t(-1));                                                  // WPAD_ERROR_NO_CONTROLLER
}
SNX_HLE("padscore", KPADInitEx) {}
// int32 KPADReadEx(chan, KPADStatus*, uint32 size, int32* error)
SNX_HLE("padscore", KPADReadEx) {
    if (hle::ArgU32(cpu, 3)) os::Mem().Write<int32_t>(hle::ArgU32(cpu, 3), -1);   // KPAD_ERROR_NO_SAMPLES
    hle::Return(cpu, 0);
}
SNX_HLE("padscore", KPADGetMplsWorkSize) { hle::Return(cpu, 0x5FE0); }
SNX_HLE("padscore", WPADIsMplsAttached) { hle::Return(cpu, uint32_t(-1)); }
SNX_HLE("padscore", WPADGetBatteryLevel) { hle::Return(cpu, 4); }
SNX_HLE("padscore", WPADCanSendStreamData) { hle::Return(cpu, 0); }

// Wii Remote / MotionPlus configuration. No Wii Remote is ever connected
// (WPADProbe above), so these only need to accept the call.
SNX_HLE("padscore", KPADSetMplsWorkarea) {}
SNX_HLE("padscore", KPADSetPosParam) {}
SNX_HLE("padscore", KPADEnableStickCrossClamp) {}
SNX_HLE("padscore", KPADEnableDPD) {}
SNX_HLE("padscore", KPADDisableDPD) {}
SNX_HLE("padscore", KPADEnableMpls) {}
SNX_HLE("padscore", KPADDisableMpls) {}
SNX_HLE("padscore", KPADGetMplsZeroDriftMode) { hle::Return(cpu, 0); }   // KPAD_MPLS_ZERODRIFT_LOOSE
SNX_HLE("padscore", KPADSetMplsZeroDriftMode) {}
SNX_HLE("padscore", KPADSetMplsDirection) {}
SNX_HLE("padscore", KPADEnableMplsDirRevise) {}
SNX_HLE("padscore", KPADDisableMplsDirRevise) {}
SNX_HLE("padscore", KPADSetMplsDirReviseBase) {}
SNX_HLE("padscore", KPADSetMplsDirReviseParam) {}
SNX_HLE("padscore", KPADEnableMplsDpdRevise) {}
SNX_HLE("padscore", KPADDisableMplsDpdRevise) {}
SNX_HLE("padscore", KPADSetMplsDpdReviseParam) {}
SNX_HLE("padscore", WPADControlMotor) {}
SNX_HLE("padscore", WPADIsMotorEnabled) { hle::Return(cpu, 0); }
SNX_HLE("padscore", WPADEnableURCC) {}
SNX_HLE("padscore", WPADDisconnect) {}

} // namespace splatnx::input
