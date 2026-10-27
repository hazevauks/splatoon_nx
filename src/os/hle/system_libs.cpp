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
#include <cstdio>
#include <cstring>
#include <string_view>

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
// uint64 _SYSGetSystemApplicationTitleId(SysAppIndex) — no system apps to jump to.
// Explicit because the generic stub would leave r4 (low word) undefined.
SNX_HLE("sysapp", _SYSGetSystemApplicationTitleId) { hle::Return64(cpu, 0); }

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

// --- UC (system configuration) -------------------------------------------------
// UCSysConfig { char name[64]; u32 access; u32 dataType; s32 error; u32 dataSize; void* data; } — 0x54
namespace {
constexpr uint32_t kUcLanguageEnglish = 1;   // 0 JPN, 1 ENG, 2 FRA, 3 GER, 4 ITA, 5 SPA, ...
constexpr uint32_t kUcCountryUsa = 49;       // Wii/Cafe country code

uint32_t UcValue(std::string_view name) {
    if (name == "cafe.language") return kUcLanguageEnglish;
    if (name == "cafe.cntry_reg") return kUcCountryUsa;
    // Everything else (parental controls p_acctN.*, ...) reads as 0 = no restriction.
    return 0;
}
} // namespace

SNX_HLE("coreinit", UCOpen) { hle::Return(cpu, 1); }   // handle >= 0
SNX_HLE("coreinit", UCClose) { hle::Return(cpu, 0); }

// UCError UCReadSysConfig(int32 handle, uint32 count, UCSysConfig* settings)
SNX_HLE("coreinit", UCReadSysConfig) {
    const uint32_t count = hle::ArgU32(cpu, 1);
    const uint32_t settings = hle::ArgU32(cpu, 2);
    for (uint32_t i = 0; settings && i < count; ++i) {
        const uint32_t e = settings + i * 0x54;
        const std::string_view name(Mem().Ptr<const char>(e), strnlen(Mem().Ptr<const char>(e), 64));
        const uint32_t size = Mem().Read<uint32_t>(e + 0x4C);
        const uint32_t data = Mem().Read<uint32_t>(e + 0x50);
        const uint32_t value = UcValue(name);
        if (data && size) {
            std::memset(Mem().Ptr<uint8_t>(data), 0, size);
            if (size == 1) Mem().Write<uint8_t>(data, uint8_t(value));
            else if (size == 2) Mem().Write<uint16_t>(data, uint16_t(value));
            else if (size >= 4) Mem().Write<uint32_t>(data, value);
        }
        Mem().Write<int32_t>(e + 0x48, 0);
    }
    hle::Return(cpu, 0);
}

// --- nn_act: one local, offline account in slot 1 --------------------------------
// nn::Result success is 0. Network-account queries report "no NNID".
namespace {
constexpr uint32_t kActSlot = 1;
constexpr uint64_t kTransferableId = 0x53504C41544E5831ull;   // fixed, non-zero ("SPLATNX1")
} // namespace

SNX_HLE("nn_act", Initialize__Q2_2nn3actFv) { hle::Return(cpu, 0); }
SNX_HLE("nn_act", Finalize__Q2_2nn3actFv) { hle::Return(cpu, 0); }
SNX_HLE("nn_act", GetSlotNo__Q2_2nn3actFv) { hle::Return(cpu, kActSlot); }
SNX_HLE("nn_act", IsSlotOccupied__Q2_2nn3actFUc) { hle::Return(cpu, hle::ArgU32(cpu, 0) == kActSlot); }
SNX_HLE("nn_act", IsNetworkAccount__Q2_2nn3actFv) { hle::Return(cpu, 0); }
SNX_HLE("nn_act", HasNfsAccount__Q2_2nn3actFv) { hle::Return(cpu, 0); }
SNX_HLE("nn_act", GetPrincipalId__Q2_2nn3actFv) { hle::Return(cpu, 0); }
SNX_HLE("nn_act", GetSimpleAddressId__Q2_2nn3actFv) { hle::Return(cpu, 0); }
SNX_HLE("nn_act", GetUtcOffset__Q2_2nn3actFv) { hle::Return64(cpu, 0); }
// Result GetTransferableIdEx(uint64* out, uint32 uniqueId, uint8 slot)
SNX_HLE("nn_act", GetTransferableIdEx__Q2_2nn3actFPULUiUc) {
    if (hle::ArgU32(cpu, 0)) Mem().Write<uint64_t>(hle::ArgU32(cpu, 0), kTransferableId ^ hle::ArgU32(cpu, 1));
    hle::Return(cpu, 0);
}
// Result GetParentalControlSlotNoEx(uint8* out, uint8 slot)
SNX_HLE("nn_act", GetParentalControlSlotNoEx__Q2_2nn3actFPUcUc) {
    if (hle::ArgU32(cpu, 0)) Mem().Write<uint8_t>(hle::ArgU32(cpu, 0), uint8_t(kActSlot));
    hle::Return(cpu, 0);
}
// Result GetCountry(char out[3])
SNX_HLE("nn_act", GetCountry__Q2_2nn3actFPc) {
    if (hle::ArgU32(cpu, 0)) std::memcpy(Mem().Ptr<char>(hle::ArgU32(cpu, 0)), "US", 3);
    hle::Return(cpu, 0);
}
// Result GetMiiName(char16_t out[11]) — UTF-16BE
SNX_HLE("nn_act", GetMiiName__Q2_2nn3actFPw) {
    if (const uint32_t out = hle::ArgU32(cpu, 0)) {
        constexpr char kName[] = "Player";
        for (uint32_t i = 0; i < sizeof(kName); ++i) Mem().Write<uint16_t>(out + 2 * i, uint16_t(kName[i]));
    }
    hle::Return(cpu, 0);
}
// Result GetUuid(ACTUuid* out) — 16 bytes
SNX_HLE("nn_act", GetUuid__Q2_2nn3actFP7ACTUuid) {
    if (const uint32_t out = hle::ArgU32(cpu, 0)) std::memcpy(Mem().Ptr<char>(out), "splatoon_nx_uuid", 16);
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

// SAVEStatus SAVEGetShared{DataTitle,SaveData}Path(uint64 titleId, const char* dir, char* buf, uint32 size)
// Paths into other titles' storage (system shared data). Nothing is mounted
// there, so the game's later FSOpen* calls fail with "not found", as on a
// console without that title.
namespace {
void SharedPath(GuestCPU* cpu, const char* fmt) {
    const uint64_t title = hle::ArgU64(cpu, 0);
    const char* dir = hle::ArgPtr<const char>(cpu, 2);
    const uint32_t buf = hle::ArgU32(cpu, 3);
    const uint32_t size = hle::ArgU32(cpu, 4);
    if (!buf || !size) {
        hle::Return(cpu, uint32_t(-1));
        return;
    }
    std::snprintf(Mem().Ptr<char>(buf), size, fmt, uint32_t(title >> 32), uint32_t(title), dir ? dir : "");
    hle::Return(cpu, 0);
}
} // namespace
SNX_HLE("nn_save", SAVEGetSharedDataTitlePath) {
    SharedPath(cpu, "/vol/storage_mlc01/sys/title/%08x/%08x/content/%s");
}
SNX_HLE("nn_save", SAVEGetSharedSaveDataPath) {
    SharedPath(cpu, "/vol/storage_mlc01/usr/save/%08x/%08x/user/common/%s");
}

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
