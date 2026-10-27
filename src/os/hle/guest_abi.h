// SPDX-License-Identifier: MIT
// ABI shared with the RebrewU-generated code.
//
// The CPU state is the `CPUState` the generated code is compiled against
// (src/runtime/rebrewu_runtime.h). HLE code refers to it as GuestCPU.
//
// PowerPC EABI as used by Cafe (GHS compiler):
//   r1 = stack pointer, r2 = SDA2 base (read-only small data), r13 = SDA base
//   r3..r10 = integer/pointer args, r3 (r3:r4 for 64-bit) = return value
//   f1..f8  = float/double args, f1 = float return
//   64-bit integer args use aligned register pairs (r3:r4, r5:r6, ...)
#pragma once

#include "runtime/rebrewu_runtime.h"

#include <cstddef>
#include <cstdint>

using GuestCPU = CPUState;

extern "C" {
/// Run the recompiled guest function at `addr` (runtime/rebrewu_runtime.cpp;
/// aborts with a log line if no function is registered there).
void splatnx_guest_call(GuestCPU* cpu, uint32_t addr);

// Upstream RebrewU's minimal import interface, kept for generators that
// emit string-based import calls.
typedef void (*RebrewuThunkFn)(GuestCPU* cpu);
void rebrewu_register_import(const char* module, const char* symbol, RebrewuThunkFn fn);
void rebrewu_call_import(const char* module, const char* symbol, GuestCPU* cpu);
}
