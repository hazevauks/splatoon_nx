// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0 (see ../../LICENSE.txt).
//
// Guest texture levels -> linear (tightly packed) texel/block rows, using
// Cemu's AddrLib. Follows LatteTextureLoader_begin / LatteTextureLoader_GetInput
// (Cemu-nx 4b465cf5 Cafe/HW/Latte/Core/LatteTextureLoader.cpp); the data is
// copied as stored (the host formats are chosen to match it), no decoding.
#pragma once

#include <cstdint>

namespace cemu_latte {

struct DetileSurface {
    uint32_t physAddr = 0;      // base level, swizzle bits removed
    uint32_t physMipAddr = 0;   // mip chain (may carry its own swizzle, see .cpp)
    uint32_t format = 0;        // Latte::E_GX2SURFFMT
    uint32_t dim = 0;           // Latte::E_DIM
    uint32_t width = 0, height = 0;
    uint32_t depth = 1;         // slices (cube maps: 6 per cube) or 3D depth
    uint32_t tileMode = 0;      // Latte::E_HWTILEMODE
    uint32_t swizzle = 0;       // pipe/bank swizzle bits (0x700)
};

struct DetileLevelInfo {
    uint32_t blocksX = 0, blocksY = 0;   // texels, or 4x4 blocks for BC formats
    uint32_t bytesPerBlock = 0;
    uint32_t slices = 0;                 // per level (3D textures shrink)
};

DetileLevelInfo GetDetileLevelInfo(const DetileSurface& surface, uint32_t mipIndex);

/// Write level `mipIndex` (all its slices, slice-major) to `out`. Guest
/// memory is [memBase, memBase + memSize); blocks outside it are left as is.
void DetileLevel(const DetileSurface& surface, uint32_t mipIndex, const uint8_t* memBase, uint64_t memSize,
                 uint8_t* out);

} // namespace cemu_latte
