// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0 (see ../../LICENSE.txt).
//
// GX2ContextState register shadowing, as GX2 sets it up. Excerpted from
// Cemu-nx 4b465cf5 Cafe/OS/libs/gx2/GX2_ContextState.cpp (register area
// sizes, the LOAD_* register lists and _GX2Context_WriteCmdRestoreState).
#pragma once

#include <cstdint>

namespace cemu_latte {

// GX2ContextState (0xA100 bytes): the shadowed register areas (0x9800
// bytes), profiling flag at 0x9800, cached restore display list size at
// 0x9804 and the display list itself at 0x9E00 (0x300 bytes).
constexpr uint32_t kContextStateSize = 0xA100;
constexpr uint32_t kContextStateProfilingOffset = 0x9800;
constexpr uint32_t kContextStateLoadDLSizeOffset = 0x9804;
constexpr uint32_t kContextStateLoadDLOffset = 0x9E00;
constexpr uint32_t kContextStateLoadDLCapacity = 0x300;

/// PM4 (host-order dwords) enabling state shadowing (CONTEXT_CONTROL) and
/// loading every shadowed register area of the context state at `stateAddr`
/// (IT_LOAD_*). Returns the dword count (at most kContextStateLoadDLCapacity / 4).
uint32_t BuildContextStateRestore(uint32_t stateAddr, uint32_t* out);

} // namespace cemu_latte
