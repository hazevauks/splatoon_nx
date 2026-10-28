// SPDX-License-Identifier: MIT
#include "os/coreinit/os_thread.h"

#include "common/log.h"
#include "os/coreinit/os_sync.h"
#include "os/coreinit/os_types.h"
#include "os/hle/hle.h"
#include "os/memory/guest_memory.h"

#include <switch.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace splatnx::os {

using namespace cafe;

/// Thrown by OSExitThread to unwind the recompiled call chain back to the
/// thread trampoline. Generated code holds no host resources that need
/// destructors, so unwinding through it is safe.
struct GuestThreadExit {
    int32_t value;
};

struct GuestThread {
    uint32_t guest_addr = 0;    // OSThread*
    ::Thread host{};
    bool host_created = false;
    GuestCPU cpu{};
    uint32_t entry = 0, argc = 0, argv = 0, stack_top = 0;
    int cafe_priority = 16;
    uint8_t affinity = kAffinityAny;

    Mutex lock{};
    CondVar exited_cv{};
    bool started = false;
    bool exited = false;
    int32_t exit_value = 0;
};

namespace {

uint32_t g_sda_base = 0, g_sda2_base = 0;
std::atomic<uint16_t> g_next_thread_id{1};

std::mutex g_threads_mutex;
std::unordered_map<uint32_t, GuestThread*> g_threads;   // OSThread* -> host record

thread_local GuestThread* tls_thread = nullptr;

OSThread* GuestStruct(const GuestThread* t) { return Mem().Ptr<OSThread>(t->guest_addr); }

GuestThread* Lookup(uint32_t guest_addr) {
    std::lock_guard lock(g_threads_mutex);
    auto it = g_threads.find(guest_addr);
    return it == g_threads.end() ? nullptr : it->second;
}

// Cafe core N -> Horizon core N (0..2).
// Horizon schedules strictly by priority per core with no time slice between
// equal priorities, so a guest thread busy-waiting on a core starves every
// other thread whose preferred core it is (Cafe games spin on sead locks
// expecting the other party on another core). Single-core masks are honoured;
// multi-core masks get a round-robin preferred core, starting away from the
// main core (1), instead of all piling onto core 1.
void ApplyAffinity(Handle h, uint8_t affinity) {
    const u32 mask = affinity & kAffinityAny ? (affinity & kAffinityAny) : kAffinityAny;
    s32 preferred;
    if (mask == kAffinityCpu0) preferred = 0;
    else if (mask == kAffinityCpu1) preferred = 1;
    else if (mask == kAffinityCpu2) preferred = 2;
    else {
        static std::atomic<uint32_t> next{0};
        static constexpr s32 kOrder[3] = {0, 2, 1};
        do preferred = kOrder[next.fetch_add(1) % 3];
        while (!(mask & (1u << preferred)));
    }
    svcSetThreadCoreMask(h, preferred, mask);
}

void ThreadTrampoline(void* arg) {
    auto* t = static_cast<GuestThread*>(arg);
    tls_thread = t;

    GuestCPU& cpu = t->cpu;
    std::memset(&cpu, 0, sizeof(cpu));
    cpu.mem = Mem().Base();
    rbrew_init_gqrs(&cpu);   // Cafe's per-thread quantization defaults
    cpu.r[1] = (t->stack_top - 8) & ~7u;   // leave room for the back-chain word
    cpu.r[2] = g_sda2_base;
    cpu.r[13] = g_sda_base;
    cpu.r[3] = t->argc;
    cpu.r[4] = t->argv;
    cpu.lr = 0;

    if (OSThread* g = GuestStruct(t)) g->state = kThreadRunning;

    int32_t result;
    try {
        hle::CallGuest(&cpu, t->entry);
        result = int32_t(cpu.r[3]);
    } catch (const GuestThreadExit& e) {
        result = e.value;
    }

    if (OSThread* g = GuestStruct(t)) {
        g->exit_value = result;
        g->state = kThreadMoribund;
    }
    mutexLock(&t->lock);
    t->exit_value = result;
    t->exited = true;
    condvarWakeAll(&t->exited_cv);
    mutexUnlock(&t->lock);
}

GuestThread* AdoptCurrentHostThread(const char* name) {
    // Host thread entering guest code without an OSThread (main thread at
    // boot): give it a guest struct in the runtime region.
    const uint32_t addr = Mem().RuntimeAlloc(sizeof(OSThread), 8);
    auto* t = new GuestThread();
    t->guest_addr = addr;
    t->started = true;
    mutexInit(&t->lock);
    condvarInit(&t->exited_cv);
    OSThread* g = Mem().Ptr<OSThread>(addr);
    g->tag = kThreadTag;
    g->state = kThreadRunning;
    g->id = g_next_thread_id++;
    g->priority = 16;
    g->base_priority = 16;
    const uint32_t name_addr = Mem().RuntimeAlloc(32, 4);
    std::strncpy(Mem().Ptr<char>(name_addr), name, 31);
    g->name = name_addr;
    std::lock_guard lock(g_threads_mutex);
    g_threads[addr] = t;
    return t;
}

} // namespace

int ToHorizonPriority(int cafe_priority) {
    // Keep Cafe's ordering but compress 32 levels into 0x24..0x33, centred on
    // libnx's default 0x2C. Leaves headroom above (audio/GPU host threads at
    // 0x20..0x23) and below (background loaders) for runtime threads.
    if (cafe_priority < 0) cafe_priority = 0;
    if (cafe_priority > 31) cafe_priority = 31;
    return 0x24 + cafe_priority / 2;
}

uint32_t CurrentCoreId() {
    const u32 core = svcGetCurrentProcessorNumber();
    return core > 2 ? 2 : core;
}

GuestThread* CurrentThread() { return tls_thread; }
GuestCPU* CurrentCPU() { return tls_thread ? &tls_thread->cpu : nullptr; }

void LogGuestThreadStates() {
    std::lock_guard lock(g_threads_mutex);
    for (const auto& [addr, t] : g_threads) {
        if (!t->started || t->exited) continue;
        const GuestCPU& c = t->cpu;   // racy snapshot of a running thread: diagnostics only
        const uint32_t name_ptr = GuestStruct(t)->name;
        const char* name = name_ptr && Mem().IsCommitted(name_ptr, 1) ? Mem().Ptr<const char>(name_ptr) : "";
        char reserve[48] = "";
        if (c.reserve_addr && Mem().IsCommitted(c.reserve_addr, 4))
            std::snprintf(reserve, sizeof(reserve), " lwarx%s 0x%08x=%08x", c.reserve_valid ? "" : "(done)",
                          c.reserve_addr, Mem().Read<uint32_t>(c.reserve_addr));
        char at31[24] = "";
        if (c.r[31] >= 0x10000000u && Mem().IsCommitted(c.r[31], 4))
            std::snprintf(at31, sizeof(at31), " [r31]=%08x", Mem().Read<uint32_t>(c.r[31]));
        // A thread blocked in OSLockMutex/OSFastMutex_Lock still has the mutex in r3.
        char mutex[48] = "";
        uint32_t owner = 0, depth = 0;
        if (DescribeMutex(c.r[3], &owner, &depth))
            std::snprintf(mutex, sizeof(mutex), " mutex(r3) owner=%08x depth=%u", owner, depth);
        SNX_INFO("watchdog", "  cpu 0x%08x %-24.24s prio %2d aff %x lr=%08x r1=%08x r3=%08x r30=%08x r31=%08x%s%s%s",
                 addr, name, t->cafe_priority, t->affinity, c.lr, c.r[1], c.r[3], c.r[30], c.r[31], at31, reserve,
                 mutex);
    }
}
uint32_t CurrentThreadGuestAddr() { return tls_thread ? tls_thread->guest_addr : 0; }

void PrepareCallbackCPU(GuestCPU& cpu, uint32_t stack_top) {
    std::memset(&cpu, 0, sizeof(cpu));
    cpu.mem = Mem().Base();
    rbrew_init_gqrs(&cpu);
    cpu.r[1] = (stack_top - 8) & ~7u;
    cpu.r[2] = g_sda2_base;
    cpu.r[13] = g_sda_base;
}

void InitThreading(uint32_t sda_base, uint32_t sda2_base) {
    g_sda_base = sda_base;
    g_sda2_base = sda2_base;
    if (!tls_thread) tls_thread = AdoptCurrentHostThread("HostMain");
}

int RunMainThread(uint32_t entry_point, uint32_t stack_size, int argc, uint32_t argv) {
    // The Cafe loader gives the main thread a stack of RPL_FILEINFO.stackSize
    // inside MEM2; carve it from the top of the runtime region instead so it
    // never collides with the game's heaps.
    const uint32_t stack_base = Mem().RuntimeAlloc(stack_size, 16);
    const uint32_t thread_addr = Mem().RuntimeAlloc(sizeof(OSThread), 8);
    if (!stack_base || !thread_addr) return -1;

    auto* t = new GuestThread();
    t->guest_addr = thread_addr;
    t->entry = entry_point;
    t->argc = uint32_t(argc);
    t->argv = argv;
    t->stack_top = stack_base + stack_size;
    t->cafe_priority = 16;
    t->affinity = kAffinityCpu1;
    mutexInit(&t->lock);
    condvarInit(&t->exited_cv);

    OSThread* g = Mem().Ptr<OSThread>(thread_addr);
    g->tag = kThreadTag;
    g->id = g_next_thread_id++;
    g->priority = 16;
    g->base_priority = 16;
    g->attr = kAffinityCpu1;
    g->stack_start = t->stack_top;
    g->stack_end = stack_base;
    g->entry_point = entry_point;
    {
        std::lock_guard lock(g_threads_mutex);
        g_threads[thread_addr] = t;
    }

    Result rc = threadCreate(&t->host, ThreadTrampoline, t, nullptr, kHostStackSize, ToHorizonPriority(16), 1);
    if (R_FAILED(rc)) {
        SNX_ERROR("thread", "main threadCreate failed 0x%x", rc);
        return -1;
    }
    t->host_created = true;
    ApplyAffinity(t->host.handle, t->affinity);
    t->started = true;
    threadStart(&t->host);
    threadWaitForExit(&t->host);
    return t->exit_value;
}

// ===========================================================================
// HLE exports
// ===========================================================================

// BOOL OSCreateThread(OSThread*, entry, argc, argv, stackTop, stackSize, priority, attr)
SNX_HLE("coreinit", OSCreateThread) {
    const uint32_t thread_addr = hle::ArgU32(cpu, 0);
    auto* t = new GuestThread();
    t->guest_addr = thread_addr;
    t->entry = hle::ArgU32(cpu, 1);
    t->argc = hle::ArgU32(cpu, 2);
    t->argv = hle::ArgU32(cpu, 3);
    t->stack_top = hle::ArgU32(cpu, 4);
    const uint32_t stack_size = hle::ArgU32(cpu, 5);
    t->cafe_priority = hle::ArgS32(cpu, 6);
    t->affinity = uint8_t(hle::ArgU32(cpu, 7));
    mutexInit(&t->lock);
    condvarInit(&t->exited_cv);

    OSThread* g = Mem().Ptr<OSThread>(thread_addr);
    if (!g) {
        delete t;
        hle::Return(cpu, 0);
        return;
    }
    std::memset(static_cast<void*>(g), 0, sizeof(OSThread));
    g->tag = kThreadTag;
    g->state = kThreadReady;
    g->attr = t->affinity;
    g->id = g_next_thread_id++;
    g->suspend_counter = 1;   // created suspended
    g->priority = t->cafe_priority;
    g->base_priority = t->cafe_priority;
    g->stack_start = t->stack_top;
    g->stack_end = t->stack_top - stack_size;
    g->entry_point = t->entry;

    // Horizon cpuid -2 = "process default core"; affinity applied below.
    const Result rc = threadCreate(&t->host, ThreadTrampoline, t, nullptr, kHostStackSize,
                                   ToHorizonPriority(t->cafe_priority), -2);
    if (R_FAILED(rc)) {
        SNX_ERROR("thread", "threadCreate failed 0x%x", rc);
        delete t;
        hle::Return(cpu, 0);
        return;
    }
    t->host_created = true;
    ApplyAffinity(t->host.handle, t->affinity);
    {
        std::lock_guard lock(g_threads_mutex);
        if (auto it = g_threads.find(thread_addr); it != g_threads.end()) {
            // Re-creating a finished OSThread in place: drop the old record.
            GuestThread* old = it->second;
            if (old->host_created && old->exited) threadClose(&old->host);
        }
        g_threads[thread_addr] = t;
    }
    hle::Return(cpu, 1);
}

// int32 OSResumeThread(OSThread*) -> previous suspend count
SNX_HLE("coreinit", OSResumeThread) {
    GuestThread* t = Lookup(hle::ArgU32(cpu, 0));
    OSThread* g = hle::ArgPtr<OSThread>(cpu, 0);
    if (!t || !g) {
        hle::Return(cpu, 0);
        return;
    }
    const int32_t prev = g->suspend_counter;
    if (prev > 0) g->suspend_counter = prev - 1;
    if (prev == 1 && !t->started) {
        t->started = true;
        threadStart(&t->host);
    }
    hle::Return(cpu, uint32_t(prev));
}

// BOOL OSJoinThread(OSThread*, int32* exitValue)
SNX_HLE("coreinit", OSJoinThread) {
    GuestThread* t = Lookup(hle::ArgU32(cpu, 0));
    if (!t) {
        hle::Return(cpu, 0);
        return;
    }
    mutexLock(&t->lock);
    while (!t->exited) condvarWait(&t->exited_cv, &t->lock);
    const int32_t value = t->exit_value;
    mutexUnlock(&t->lock);
    if (const uint32_t out = hle::ArgU32(cpu, 1)) Mem().Write<int32_t>(out, value);
    hle::Return(cpu, 1);
}

SNX_HLE("coreinit", OSExitThread) {
    throw GuestThreadExit{hle::ArgS32(cpu, 0)};
}

SNX_HLE("coreinit", OSGetCurrentThread) {
    if (!tls_thread) tls_thread = AdoptCurrentHostThread("HostThread");
    hle::Return(cpu, tls_thread->guest_addr);
}

SNX_HLE("coreinit", OSSetThreadPriority) {
    GuestThread* t = Lookup(hle::ArgU32(cpu, 0));
    OSThread* g = hle::ArgPtr<OSThread>(cpu, 0);
    const int32_t prio = hle::ArgS32(cpu, 1);
    if (!t || !g || prio < 0 || prio > 31) {
        hle::Return(cpu, 0);
        return;
    }
    t->cafe_priority = prio;
    g->priority = prio;
    g->base_priority = prio;
    if (t->host_created) svcSetThreadPriority(t->host.handle, ToHorizonPriority(prio));
    hle::Return(cpu, 1);
}

SNX_HLE("coreinit", OSGetThreadPriority) {
    OSThread* g = hle::ArgPtr<OSThread>(cpu, 0);
    hle::Return(cpu, g ? uint32_t(int32_t(g->priority)) : 16);
}

SNX_HLE("coreinit", OSSetThreadAffinity) {
    GuestThread* t = Lookup(hle::ArgU32(cpu, 0));
    OSThread* g = hle::ArgPtr<OSThread>(cpu, 0);
    const uint8_t affinity = uint8_t(hle::ArgU32(cpu, 1) & kAffinityAny);
    if (!t || !g) {
        hle::Return(cpu, 0);
        return;
    }
    t->affinity = affinity;
    g->attr = uint8_t((g->attr & ~kAffinityAny) | affinity);
    if (t->host_created) ApplyAffinity(t->host.handle, affinity);
    hle::Return(cpu, 1);
}

SNX_HLE("coreinit", OSSetThreadName) {
    if (OSThread* g = hle::ArgPtr<OSThread>(cpu, 0)) g->name = hle::ArgU32(cpu, 1);
}

SNX_HLE("coreinit", OSYieldThread) {
    svcSleepThread(YieldType_WithoutCoreMigration);
}

// void OSSleepTicks(OSTime ticks) — 64-bit arg in r3:r4
SNX_HLE("coreinit", OSSleepTicks) {
    const int64_t ticks = int64_t(hle::ArgU64(cpu, 0));
    // Cafe timebase: 62.15625 MHz (bus clock / 4).
    const int64_t ns = ticks > 0 ? int64_t((__int128)ticks * 1000000000 / 62156250) : 0;
    svcSleepThread(ns);
}

SNX_HLE("coreinit", OSGetCoreId) { hle::Return(cpu, CurrentCoreId()); }
SNX_HLE("coreinit", OSGetMainCoreId) { hle::Return(cpu, 1); }

SNX_HLE("coreinit", OSGetThreadSpecific) {
    const uint32_t id = hle::ArgU32(cpu, 0);
    OSThread* g = tls_thread ? Mem().Ptr<OSThread>(tls_thread->guest_addr) : nullptr;
    hle::Return(cpu, (g && id < 0x10) ? uint32_t(g->specific[id]) : 0);
}

SNX_HLE("coreinit", OSSetThreadSpecific) {
    const uint32_t id = hle::ArgU32(cpu, 0);
    OSThread* g = tls_thread ? Mem().Ptr<OSThread>(tls_thread->guest_addr) : nullptr;
    if (g && id < 0x10) g->specific[id] = hle::ArgU32(cpu, 1);
}

SNX_HLE("coreinit", OSInitThreadQueue) {
    if (uint8_t* q = hle::ArgPtr<uint8_t>(cpu, 0)) std::memset(q, 0, 0x10);
}

// Splatoon calls this during shutdown; nothing to block on the Switch.
SNX_HLE("coreinit", OSBlockThreadsOnExit) {}

} // namespace splatnx::os
