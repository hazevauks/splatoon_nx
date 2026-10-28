// SPDX-License-Identifier: MIT
// proc_ui / sysapp / coreinit system-info HLE: application lifecycle.
//
// Online services (nn_act, nn_olv, nn_boss, nn_fp, nn_ndm, nsysnet,
// nlibcurl) are intentionally left to the logging stub, which returns 0;
// where 0 means "success" in a way that leads the game into network code
// paths, add explicit failures here as they show up in the log.
#include "common/log.h"
#include "os/hle/hle.h"
#include "os/memory/guest_memory.h"

#include <switch.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <iterator>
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
// uint64 _SYSGetSystemApplicationTitleId(SysAppIndex) — USA title ids (JPN + 0x100).
// Not only for jumping to apps: FFL keeps its Mii database in Mii Maker's
// save (usr/save/00050010/1004a100/user/common/db), found through index 4.
SNX_HLE("sysapp", _SYSGetSystemApplicationTitleId) {
    static constexpr uint64_t kJpn[] = {
        0x0005001010040000ull,   // 0 Wii U Menu
        0x0005001010047000ull,   // 1 System Settings
        0x0005001010048000ull,   // 2 Parental Controls
        0x0005001010049000ull,   // 3 User Settings
        0x000500101004A000ull,   // 4 Mii Maker
        0x000500101004B000ull,   // 5 Account Settings
        0x000500101004C000ull,   // 6 Daily Log
        0x000500101004D000ull,   // 7 Notifications
        0x000500101004E000ull,   // 8 Health and Safety Information
        0x0005001B10059000ull,   // 9 Electronic Manual
        0x000500101005A000ull,   // 10 Wii U Chat
        0x0005001010062000ull,   // 11 Software/Data Transfer
    };
    const uint32_t index = hle::ArgU32(cpu, 0);
    const uint64_t title = index < std::size(kJpn) ? kJpn[index] + 0x100 : 0;
    SNX_INFO("sysapp", "_SYSGetSystemApplicationTitleId(%u) -> %016llx", index, static_cast<unsigned long long>(title));
    hle::Return64(cpu, title);
}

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

// --- nn_fp: friend service, offline ----------------------------------------------
// nn::Result LoginAsync(void (*callback)(nn::Result, void*), void* param)
// Splatoon waits on an event its callback signals, so the request must
// complete. Offline, Cemu completes it at once with success (anything else
// soft-locks Splatoon); the callback runs here, before the game waits.
// nn::Result is a class, passed by pointer: it goes in a small frame below
// the caller's stack pointer (back chain, LR save word, result).
namespace {
void CompleteFpAsync(GuestCPU* cpu) {
    const uint32_t callback = hle::ArgU32(cpu, 0), param = hle::ArgU32(cpu, 1);
    if (callback) {
        const uint32_t sp = cpu->r[1], frame = sp - 32;
        Mem().Write<uint32_t>(frame, sp);
        Mem().Write<uint32_t>(frame + 16, 0);   // nn::Result success
        cpu->r[1] = frame;
        cpu->r[3] = frame + 16;
        cpu->r[4] = param;
        hle::CallGuest(cpu, callback);
        cpu->r[1] = sp;
    }
    hle::Return(cpu, 0);
}
} // namespace
SNX_HLE("nn_fp", LoginAsync__Q2_2nn2fpFPFQ2_2nn6ResultPv_vPv) { CompleteFpAsync(cpu); }
SNX_HLE("nn_fp", RegisterAccountAsync__Q2_2nn2fpFPFQ2_2nn6ResultPv_vPv) { CompleteFpAsync(cpu); }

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
// --- The account's Mii ------------------------------------------------------------
// FFLStoreData (0x60 bytes) is the 3DS "Ver3" Mii format, little-endian fields
// even on Wii U (FFL swaps on load), with a CRC16-CCITT (XMODEM) of bytes
// 0x00..0x5D stored big-endian at 0x5E — FFL rejects the Mii otherwise (sead
// assert at boot). Values are Mii Maker's default male Mii.
namespace {
uint16_t Crc16Ccitt(const uint8_t* p, size_t n) {
    uint16_t crc = 0;
    for (size_t i = 0; i < n; ++i) {
        crc ^= uint16_t(p[i] << 8);
        for (int b = 0; b < 8; ++b) crc = (crc & 0x8000) ? uint16_t((crc << 1) ^ 0x1021) : uint16_t(crc << 1);
    }
    return crc;
}

void BuildDefaultMii(uint8_t (&d)[0x60]) {
    std::memset(d, 0, sizeof(d));
    auto le16 = [&](size_t o, uint32_t v) { d[o] = uint8_t(v); d[o + 1] = uint8_t(v >> 8); };
    auto le32 = [&](size_t o, uint32_t v) { le16(o, v & 0xFFFF); le16(o + 2, v >> 16); };
    auto utf16le = [&](size_t o, const char* s) {
        for (size_t i = 0; i < 10 && s[i]; ++i) le16(o + 2 * i, uint8_t(s[i]));
    };
    d[0x00] = 3;                                   // version
    d[0x01] = 0x01;                                // copyable
    d[0x03] = 4 << 4;                              // device origin: Wii U
    std::memcpy(&d[0x04], "SPLATNX0", 8);          // author (system) id
    // Mii id (big-endian u32): normal | valid | 28-bit creation time; then MAC.
    const uint32_t id = 0x80000000u | 0x10000000u | 0x0A5B1C2u;
    d[0x0C] = uint8_t(id >> 24); d[0x0D] = uint8_t(id >> 16); d[0x0E] = uint8_t(id >> 8); d[0x0F] = uint8_t(id);
    const uint8_t mac[6] = {0x00, 0x1F, 0x32, 0x53, 0x4E, 0x58};
    std::memcpy(&d[0x10], mac, 6);
    le16(0x18, 0);                                 // male, no birthday, red, not favourite
    utf16le(0x1A, "Player");
    d[0x2E] = 64;                                  // height
    d[0x2F] = 64;                                  // build
    d[0x30] = 0;                                   // face type 0, skin 0
    d[0x31] = 0;                                   // no wrinkles / makeup
    d[0x32] = 33;                                  // hair type
    d[0x33] = 1;                                   // hair colour, no flip
    le32(0x34, 2 | (0 << 6) | (4 << 9) | (3 << 13) | (4 << 16) | (2 << 21) | (12u << 25));   // eyes
    le32(0x38, 6 | (1 << 5) | (4 << 8) | (3 << 12) | (6 << 16) | (2 << 21) | (10u << 25));  // eyebrows
    le16(0x3C, 1 | (4 << 5) | (9 << 9));                                                    // nose
    le16(0x3E, 23 | (0 << 6) | (4 << 9) | (3 << 13));                                       // mouth
    le16(0x40, 13);                                                                         // mouth y, no mustache
    le16(0x42, (4 << 6) | (10 << 10));                                                      // no beard
    le16(0x44, (4 << 7) | (10 << 11));                                                      // no glasses
    le16(0x46, (4 << 1) | (2 << 5) | (20 << 10));                                           // no mole
    utf16le(0x48, "Player");                       // creator name
    const uint16_t crc = Crc16Ccitt(d, 0x5E);
    d[0x5E] = uint8_t(crc >> 8);
    d[0x5F] = uint8_t(crc);
}

void WriteDefaultMii(uint32_t out) {
    uint8_t d[0x60];
    BuildDefaultMii(d);
    std::memcpy(Mem().Ptr<uint8_t>(out), d, sizeof(d));
}
} // namespace

// Result GetMii(FFLStoreData* out)
SNX_HLE("nn_act", GetMii__Q2_2nn3actFP12FFLStoreData) {
    if (hle::ArgU32(cpu, 0)) WriteDefaultMii(hle::ArgU32(cpu, 0));
    hle::Return(cpu, 0);
}
// Result GetMiiEx(FFLStoreData* out, uint8 slot)
SNX_HLE("nn_act", GetMiiEx__Q2_2nn3actFP12FFLStoreDataUc) {
    if (hle::ArgU32(cpu, 0)) WriteDefaultMii(hle::ArgU32(cpu, 0));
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
// Paths into other titles' storage (system shared data). /vol/storage_mlc01
// maps to sdmc:/switch/splatoon_nx/mlc01 (Cemu layout); titles not copied
// there fail FSOpen* with "not found", as on a console without them.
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
    SNX_INFO("save", "shared path -> %s", Mem().Ptr<const char>(buf));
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
