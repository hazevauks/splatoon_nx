// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0 (see ../../LICENSE.txt).
//
// GX2CalcSurfaceSizeAndAlignment as GX2 computes it, on the guest GX2Surface
// (0x74 bytes, big-endian). Excerpted from Cemu-nx 4b465cf5
// Cafe/OS/libs/gx2/GX2_Surface.cpp; field access goes through explicit
// big-endian loads/stores instead of Cemu's betype structs.
#pragma once

#include <cstdint>

namespace cemu_latte {

/// Fills tileMode (defaults resolved), numLevels, swizzle (stop level),
/// imageSize, alignment, pitch, mipSize and mipOffset[] of `surface`.
void CalcSurfaceSizeAndAlignment(uint8_t* surface);

} // namespace cemu_latte
