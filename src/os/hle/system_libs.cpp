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
#include <cstring>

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

// --- MCP (system settings) -----------------------------------------------------
// The console identity is fixed to a retail USA Wii U, matching the AGME01
// (USA) dump. MCPRegion bits: 1 = JPN, 2 = USA, 4 = EUR.
namespace {
constexpr uint32_t kMcpRegionUsa = 2;
} // namespace

// int32 MCP_Open() -> handle (>= 0) or error
SNX_HLE("coreinit", MCP_Open) { hle::Return(cpu, 1); }
SNX_HLE("coreinit", MCP_Close) { hle::Return(cpu, 0); }

// MCPError MCP_GetSysProdSettings(int32 handle, MCPSysProdSettings* out) — 0x46 bytes:
//   0x00 u32 product_area   0x04 u16 eeprom_version  0x08 u32 game_region
//   0x10 char ntsc_pal[5]   0x15 char wifi_5ghz_country_code[4]
//   0x19 u8 country_rev     0x1A char code_id[8]     0x22 char serial_id[12]
//   0x32 char model_number[16]                       0x42 u32 version
SNX_HLE("coreinit", MCP_GetSysProdSettings) {
    const uint32_t out = hle::ArgU32(cpu, 1);
    if (!out) {
        hle::Return(cpu, uint32_t(-1));   // any negative MCPError
        return;
    }
    std::memset(Mem().Ptr<uint8_t>(out), 0, 0x46);
    Mem().Write<uint32_t>(out + 0x00, kMcpRegionUsa);
    Mem().Write<uint16_t>(out + 0x04, 1);
    Mem().Write<uint32_t>(out + 0x08, kMcpRegionUsa);
    std::memcpy(Mem().Ptr<char>(out + 0x10), "NTSC", 4);
    std::memcpy(Mem().Ptr<char>(out + 0x15), "US", 2);
    std::memcpy(Mem().Ptr<char>(out + 0x1A), "FW", 2);
    std::memcpy(Mem().Ptr<char>(out + 0x22), "000000000", 9);
    std::memcpy(Mem().Ptr<char>(out + 0x32), "WUP-101(02)", 11);
    hle::Return(cpu, 0);
}

// --- Loader / exceptions / save --------------------------------------------------
// OSDynLoad_Error OSDynLoad_GetLoaderHeapStatistics(OSDynLoad_LoaderHeapStatistics* out)
// { codeHeapUsed, unk, codeHeapFree, codeHeapLargestFree, dataHeapUsed, unk } — the
// host has no separate loader heaps, so report them empty (the game only logs it).
SNX_HLE("coreinit", OSDynLoad_GetLoaderHeapStatistics) {
    if (const uint32_t out = hle::ArgU32(cpu, 0)) std::memset(Mem().Ptr<uint8_t>(out), 0, 0x18);
    hle::Return(cpu, 0);
}

// Guest exceptions (DSI/ISI/program) are host faults here and are reported by
// the runtime's fault handler; the game's crash-screen callback is not used.
// OSExceptionCallbackFn OSSetExceptionCallback[Ex](...) -> previous callback
SNX_HLE("coreinit", OSSetExceptionCallback) { hle::Return(cpu, 0); }
SNX_HLE("coreinit", OSSetExceptionCallbackEx) { hle::Return(cpu, 0); }

// The save volume is mounted by the VFS at /vol/save (sdmc:/switch/splatoon_nx/save).
SNX_HLE("nn_save", SAVEInit) { hle::Return(cpu, 0); }

// --- Hardware registers / drivers ----------------------------------------------
// Latte/Espresso MMIO does not exist on the Switch: reads return 0, writes are
// dropped. OSDriver_Register only records driver callbacks on Cafe.
SNX_HLE("coreinit", OSReadRegister16) { hle::Return(cpu, 0); }
SNX_HLE("coreinit", __OSReadRegister32Ex) { hle::Return(cpu, 0); }
SNX_HLE("coreinit", __OSWriteRegister32Ex) {}
SNX_HLE("coreinit", OSDriver_Register) { hle::Return(cpu, 0); }

// Running out of "real" Cafe exit paths: unwind the main thread by ending
// the process cleanly; the platform loop notices and shuts down.
SNX_HLE("coreinit", exit) { g_exit_requested = true; }
SNX_HLE("coreinit", _Exit) { g_exit_requested = true; }

} // namespace splatnx::os
