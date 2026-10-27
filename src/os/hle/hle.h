// SPDX-License-Identifier: MIT
// High-level emulation (HLE) of Cafe OS libraries.
//
// Every function the RPX imports (coreinit, gx2, vpad, snd_core, ...) is
// replaced by a host function with the signature `void fn(GuestCPU*)` that
// reads its arguments from the guest registers and writes the result back.
//
//   SNX_HLE("coreinit", OSGetCoreId) {
//       hle::Return(cpu, CurrentCore());
//   }
//
// Imports that have no implementation resolve to a logging stub that returns
// 0, so the game keeps running and the log tells us what to implement next
// (the list is the output of `rpx_info --imports`).
#pragma once

#include "os/hle/guest_abi.h"
#include "os/memory/guest_memory.h"

#include <bit>
#include <cstdint>
#include <string_view>

namespace splatnx::loader { class RpxImage; }

namespace splatnx::hle {

using HleFn = void (*)(GuestCPU*);

void Register(std::string_view module, std::string_view symbol, HleFn fn);
/// Registered function or nullptr.
[[nodiscard]] HleFn Find(std::string_view module, std::string_view symbol);
/// Registered function, or a per-symbol logging stub (never nullptr).
[[nodiscard]] HleFn FindOrStub(std::string_view module, std::string_view symbol);

/// Bind every import of the RPX to its HLE function — both the loader-area
/// stub (0xC000xxxx, what relocated data pointers resolve to) and the
/// pre-link trampoline the recompiled code calls — and write the values of
/// data imports (variables such as coreinit::MEMAllocFromDefaultHeap) at
/// their stub slot and pre-link address. Call after guest memory is
/// committed and every RegisterDataImport is done.
void BindImports(const loader::RpxImage& image);
[[nodiscard]] HleFn FindByStubAddress(uint32_t guest_addr);

/// Value of a data import (a coreinit global variable). On Cafe the loader
/// links the code to the RPL's variable; recompiled code reads the import
/// slot itself, so the variable's *value* is stored there.
void RegisterDataImport(std::string_view module, std::string_view symbol, uint32_t value);

/// Call a guest function (thread entry points, alarm/callback pointers).
/// Import stubs are routed straight to their HLE implementation.
void CallGuest(GuestCPU* cpu, uint32_t addr);

/// Reserve a fake "code" address in the runtime region that dispatches to a
/// host function — used when the OS must hand the game a function pointer
/// (MEMAllocFromDefaultHeap & co).
uint32_t MakeHostThunk(HleFn fn);

/// Guest address of an RPL export for OSDynLoad_FindExport: a named host
/// thunk for functions (the logging stub when unimplemented, so the log
/// still names it), or a word holding a registered data import's value.
/// Returns 0 for unknown data exports. Stable per module.symbol.
uint32_t ExportAddress(std::string_view module, std::string_view symbol, bool is_data);

/// Log the guest call stack by walking the PowerPC back chain from r1
/// (saved LR at back_chain + 4). Recompiled code keeps real stack frames in
/// guest memory, so this works for crashes inside game code as well.
void LogGuestBacktrace(const GuestCPU* cpu);

/// Watchdog support: number of HLE calls so far, and one log line per host
/// thread with its guest thread, its last HLE call ("IN" = still inside it,
/// i.e. blocked there) and the calls made since the previous report.
[[nodiscard]] uint64_t TotalCalls();
void LogCallTraces();

// --- Argument helpers ------------------------------------------------------
inline uint32_t ArgU32(const GuestCPU* c, int i) { return c->r[3 + i]; }
inline int32_t ArgS32(const GuestCPU* c, int i) { return int32_t(c->r[3 + i]); }
/// 64-bit integer occupying register pair `first_reg_index` (0 => r3:r4).
inline uint64_t ArgU64(const GuestCPU* c, int first_reg_index) {
    return (uint64_t(c->r[3 + first_reg_index]) << 32) | c->r[4 + first_reg_index];
}
inline double ArgF64(const GuestCPU* c, int i) { return c->f[1 + i]; }
inline float ArgF32(const GuestCPU* c, int i) { return float(c->f[1 + i]); }

template <typename T>
inline T* ArgPtr(const GuestCPU* c, int i) { return os::Mem().Ptr<T>(c->r[3 + i]); }

inline void Return(GuestCPU* c, uint32_t v) { c->r[3] = v; }
inline void Return64(GuestCPU* c, uint64_t v) { c->r[3] = uint32_t(v >> 32); c->r[4] = uint32_t(v); }
inline void ReturnF(GuestCPU* c, double v) { c->f[1] = v; }

struct AutoRegister {
    AutoRegister(const char* module, const char* symbol, HleFn fn) { Register(module, symbol, fn); }
};

} // namespace splatnx::hle

#define SNX_HLE_CONCAT2(a, b) a##b
#define SNX_HLE_CONCAT(a, b) SNX_HLE_CONCAT2(a, b)

/// Define and auto-register an HLE function. Body receives `GuestCPU* cpu`.
#define SNX_HLE(module, name)                                                              \
    static void hle_##name(GuestCPU* cpu);                                                 \
    static const ::splatnx::hle::AutoRegister SNX_HLE_CONCAT(hle_reg_, name){module, #name, \
                                                                            hle_##name};   \
    static void hle_##name([[maybe_unused]] GuestCPU* cpu)
