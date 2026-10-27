// SPDX-License-Identifier: MIT
// OSDynLoad: run-time loading of system RPLs.
//
// Splatoon loads erreula.rpl (the system error / EULA viewer) by hand with
// OSDynLoad_Acquire + OSDynLoad_FindExport instead of importing it. There
// are no RPLs on the Switch, so every module "loads" and its exports resolve
// to HLE functions by module.symbol — exactly like static imports. Exports
// without an implementation resolve to the named logging stub.
#include "os/hle/hle.h"
#include "os/memory/guest_memory.h"

#include "common/log.h"

#include <algorithm>
#include <cctype>
#include <mutex>
#include <string>
#include <unordered_map>

namespace splatnx::os {

namespace {

constexpr uint32_t kErrNotFound = 0xBAD10023u;   // any non-zero OSDynLoad_Error fails the lookup

struct DynLoadState {
    std::mutex mutex;
    std::unordered_map<std::string, uint32_t> handles;   // module -> handle
    std::unordered_map<uint32_t, std::string> modules;   // handle -> module
    uint32_t alloc_fn = 0, free_fn = 0;
};

DynLoadState& S() {
    static DynLoadState s;
    return s;
}

/// "erreula.rpl", "/vol/.../erreula.rpl", "ERREULA" -> "erreula" (HLE module key).
std::string ModuleKey(const char* name) {
    std::string m(name ? name : "");
    if (auto slash = m.find_last_of('/'); slash != std::string::npos) m.erase(0, slash + 1);
    if (m.size() > 4 && m.compare(m.size() - 4, 4, ".rpl") == 0) m.resize(m.size() - 4);
    std::transform(m.begin(), m.end(), m.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return m;
}

} // namespace

// OSDynLoad_Error OSDynLoad_SetAllocator(OSDynLoadAllocFn alloc, OSDynLoadFreeFn free)
// Nothing is ever loaded into guest memory, so the allocator is only kept for
// OSDynLoad_GetAllocator.
SNX_HLE("coreinit", OSDynLoad_SetAllocator) {
    std::lock_guard lock(S().mutex);
    S().alloc_fn = hle::ArgU32(cpu, 0);
    S().free_fn = hle::ArgU32(cpu, 1);
    hle::Return(cpu, 0);
}

SNX_HLE("coreinit", OSDynLoad_GetAllocator) {
    std::lock_guard lock(S().mutex);
    if (hle::ArgU32(cpu, 0)) Mem().Write<uint32_t>(hle::ArgU32(cpu, 0), S().alloc_fn);
    if (hle::ArgU32(cpu, 1)) Mem().Write<uint32_t>(hle::ArgU32(cpu, 1), S().free_fn);
    hle::Return(cpu, 0);
}

// OSDynLoad_Error OSDynLoad_Acquire(const char* name, OSDynLoad_Module* out)
SNX_HLE("coreinit", OSDynLoad_Acquire) {
    const std::string module = ModuleKey(hle::ArgPtr<const char>(cpu, 0));
    uint32_t handle;
    {
        std::lock_guard lock(S().mutex);
        auto it = S().handles.find(module);
        if (it == S().handles.end()) {
            handle = Mem().RuntimeAlloc(4, 4);   // unique, never-dereferenced handle
            S().handles.emplace(module, handle);
            S().modules.emplace(handle, module);
            SNX_INFO("dynload", "acquire %s -> HLE (handle 0x%08x)", module.c_str(), handle);
        } else {
            handle = it->second;
        }
    }
    if (hle::ArgU32(cpu, 1)) Mem().Write<uint32_t>(hle::ArgU32(cpu, 1), handle);
    hle::Return(cpu, 0);
}

SNX_HLE("coreinit", OSDynLoad_Release) {}

// OSDynLoad_Error OSDynLoad_FindExport(OSDynLoad_Module, BOOL isData, const char* name, void** out)
SNX_HLE("coreinit", OSDynLoad_FindExport) {
    const bool is_data = hle::ArgU32(cpu, 1) != 0;
    const char* name = hle::ArgPtr<const char>(cpu, 2);
    const uint32_t out = hle::ArgU32(cpu, 3);
    std::string module;
    {
        std::lock_guard lock(S().mutex);
        auto it = S().modules.find(hle::ArgU32(cpu, 0));
        if (it != S().modules.end()) module = it->second;
    }
    const uint32_t addr = (module.empty() || !name) ? 0 : hle::ExportAddress(module, name, is_data);
    if (out) Mem().Write<uint32_t>(out, addr);
    if (!addr) SNX_WARN("dynload", "export not found: %s.%s", module.c_str(), name ? name : "?");
    hle::Return(cpu, addr ? 0 : kErrNotFound);
}

// --- erreula.rpl --------------------------------------------------------------
// The error viewer never appears: state stays "hidden" and no button is ever
// decided. The remaining exports (Create/Destroy/Calc/Draw*/Appear*/...) are
// accepted as no-ops. Names are the Rpl wrappers the game resolves.
namespace {
void ErrEulaNoop(GuestCPU* cpu) { hle::Return(cpu, 0); }

const hle::AutoRegister kErrEula[] = {
    {"erreula", "ErrEulaCreate__3RplFPUcQ3_2nn7erreula10RegionTypeQ3_2nn7erreula8LangTypeP8FSClient", ErrEulaNoop},
    {"erreula", "ErrEulaDestroy__3RplFv", ErrEulaNoop},
    {"erreula", "ErrEulaCalc__3RplFRCQ3_2nn7erreula14ControllerInfo", ErrEulaNoop},
    {"erreula", "ErrEulaDrawTV__3RplFv", ErrEulaNoop},
    {"erreula", "ErrEulaDrawDRC__3RplFv", ErrEulaNoop},
    {"erreula", "ErrEulaAppearError__3RplFRCQ3_2nn7erreula9AppearArg", ErrEulaNoop},
    {"erreula", "ErrEulaDisappearError__3RplFv", ErrEulaNoop},
    {"erreula", "ErrEulaAppearHomeNixSign__3RplFRCQ3_2nn7erreula14HomeNixSignArg", ErrEulaNoop},
    {"erreula", "ErrEulaDisappearHomeNixSign__3RplFv", ErrEulaNoop},
    {"erreula", "ErrEulaIsAppearHomeNixSign__3RplFv", ErrEulaNoop},
    {"erreula", "ErrEulaChangeLang__3RplFQ3_2nn7erreula8LangType", ErrEulaNoop},
    {"erreula", "ErrEulaSetVersion__3RplFi", ErrEulaNoop},
    {"erreula", "ErrEulaSetControllerRemo__3RplFQ3_2nn7erreula14ControllerType", ErrEulaNoop},
    {"erreula", "ErrEulaPlayAppearSE__3RplFb", ErrEulaNoop},
    {"erreula", "ErrEulaJump__3RplFPCcUi", ErrEulaNoop},
    {"erreula", "ErrEulaGetStateErrorViewer__3RplFv", ErrEulaNoop},   // 0 = hidden
    {"erreula", "ErrEulaIsSelectCursorActive__3RplFv", ErrEulaNoop},
    {"erreula", "ErrEulaIsDecideSelectButtonError__3RplFv", ErrEulaNoop},
    {"erreula", "ErrEulaIsDecideSelectLeftButtonError__3RplFv", ErrEulaNoop},
    {"erreula", "ErrEulaIsDecideSelectRightButtonError__3RplFv", ErrEulaNoop},
    {"erreula", "ErrEulaGetSelectButtonNumError__3RplFv", ErrEulaNoop},
    {"erreula", "ErrEulaGetResultType__3RplFv", ErrEulaNoop},
    {"erreula", "ErrEulaGetResultCode__3RplFv", ErrEulaNoop},
};
} // namespace

} // namespace splatnx::os
