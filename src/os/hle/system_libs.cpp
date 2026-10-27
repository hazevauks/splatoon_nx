// SPDX-License-Identifier: MIT
// proc_ui / sysapp / coreinit system-info HLE: application lifecycle.
//
// Online services (nn_act, nn_olv, nn_boss, nn_fp, nn_ndm, nsysnet,
// nlibcurl) are intentionally left to the logging stub, which returns 0;
// where 0 means "success" in a way that leads the game into network code
// paths, add explicit failures here as they show up in the log.
#include "os/hle/hle.h"
#include "os/memory/guest_memory.h"

#include <switch.h>

#include <atomic>

namespace splatnx::os {

namespace {
enum ProcUIStatus : uint32_t { kInForeground = 0, kInBackground = 1, kReleaseForeground = 2, kExiting = 3 };
std::atomic<bool> g_exit_requested{false};
} // namespace

/// Platform loop -> game: HOME menu "close software" or applet exit.
void RequestGameExit() { g_exit_requested = true; }

SNX_HLE("proc_ui", ProcUIInit) {}
SNX_HLE("proc_ui", ProcUIShutdown) {}
SNX_HLE("proc_ui", ProcUIRegisterCallback) {}
SNX_HLE("proc_ui", ProcUIDrawDoneRelease) {}
// ProcUIStatus ProcUIProcessMessages(BOOL block)
SNX_HLE("proc_ui", ProcUIProcessMessages) {
    hle::Return(cpu, g_exit_requested ? kExiting : kInForeground);
}

// The HOME button is handled by Horizon itself (the game is suspended by
// the system applet), so the Cafe HOME menu is never requested.
SNX_HLE("coreinit", OSEnableHomeButtonMenu) {}

// Returning to the Wii U menu = exit the NRO.
SNX_HLE("sysapp", SYSLaunchMenu) { g_exit_requested = true; }
SNX_HLE("sysapp", SYSRelaunchTitle) { g_exit_requested = true; }

// OSSystemInfo { u32 busClockSpeed, coreClockSpeed; OSTime baseTime; ... } — 0x20
SNX_HLE("coreinit", OSGetSystemInfo) {
    static uint32_t info = 0;
    if (!info) {
        info = Mem().RuntimeAlloc(0x20, 8);
        Mem().Write<uint32_t>(info + 0x0, 248625000);   // bus clock
        Mem().Write<uint32_t>(info + 0x4, 1243125000);  // core clock
        Mem().Write<uint64_t>(info + 0x8, 0);           // base time
    }
    hle::Return(cpu, info);
}

SNX_HLE("coreinit", bspGetHardwareVersion) {
    if (hle::ArgU32(cpu, 0)) Mem().Write<uint32_t>(hle::ArgU32(cpu, 0), 0x26100010);   // retail Cafe
    hle::Return(cpu, 0);
}

// Running out of "real" Cafe exit paths: unwind the main thread by ending
// the process cleanly; the platform loop notices and shuts down.
SNX_HLE("coreinit", exit) { g_exit_requested = true; }
SNX_HLE("coreinit", _Exit) { g_exit_requested = true; }

} // namespace splatnx::os
