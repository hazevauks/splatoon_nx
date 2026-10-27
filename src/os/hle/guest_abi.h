// SPDX-License-Identifier: MIT
// ABI shared with the RebrewU-generated code.
//
// This mirrors `runtime/include/rebrewu_runtime.h` from RebrewU (struct
// layout and C symbol names must match exactly — the generated .cpp files
// include RebrewU's header and link against the definitions in this runtime).
// If RebrewU changes the struct, update it here; the static_asserts catch
// size drift.
//
// PowerPC EABI as used by Cafe (GHS compiler):
//   r1 = stack pointer, r2 = SDA2 base (read-only small data), r13 = SDA base
//   r3..r10 = integer/pointer args, r3 (r3:r4 for 64-bit) = return value
//   f1..f8  = float/double args, f1 = float return
//   64-bit integer args use aligned register pairs (r3:r4, r5:r6, ...)
#pragma once

#include <cstddef>
#include <cstdint>

extern "C" {

extern uint8_t* rebrewu_mem_base;
extern size_t rebrewu_mem_size;

typedef struct {
    uint32_t gpr[32];
    double fpr[32];
    uint32_t cr;
    uint32_t lr;
    uint32_t ctr;
    uint32_t xer;
    uint32_t pc;
} GuestCPU;

typedef void (*RebrewuThunkFn)(GuestCPU* cpu);

void rebrewu_register_import(const char* module, const char* symbol, RebrewuThunkFn fn);
void rebrewu_call_import(const char* module, const char* symbol, GuestCPU* cpu);
void rebrewu_init(void* mem, size_t mem_size);
void rebrewu_shutdown(void);

/// Provided by the generated code (or its adapter): run the guest function at
/// `addr` on `cpu` and return when it returns. Weak default in hle.cpp logs
/// and returns — that is the "bootstrap mode" without game code.
void splatnx_guest_call(GuestCPU* cpu, uint32_t addr);
}

static_assert(offsetof(GuestCPU, fpr) == 128);
static_assert(sizeof(GuestCPU) == 128 + 256 + 20 + 4 /* tail padding to 8 */);
