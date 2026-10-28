// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0 (see ../../LICENSE.txt).
//
// See GX2SurfaceCalc.h. Bodies follow Cemu-nx 4b465cf5 GX2_Surface.cpp
// (GX2CalculateSurfaceInfo, _GX2AdjustLevelCount, _CalculateLevels,
// GX2CalcSurfaceSizeAndAlignment); the uninitialized-surface workaround and
// logging are left out.
#include "glue/GX2SurfaceCalc.h"

#include "Cafe/HW/Latte/Core/LatteConst.h"
#include "Cafe/HW/Latte/ISA/LatteReg.h"
#include "Cafe/HW/Latte/LatteAddrLib/LatteAddrLib.h"

#include <algorithm>

namespace cemu_latte {

namespace {

// GX2Surface field offsets.
constexpr uint32 kDim = 0x00, kWidth = 0x04, kHeight = 0x08, kDepth = 0x0C, kNumLevels = 0x10, kFormat = 0x14,
                 kAA = 0x18, kResFlag = 0x1C, kImageSize = 0x20, kMipSize = 0x28, kTileMode = 0x30, kSwizzle = 0x34,
                 kAlignment = 0x38, kPitch = 0x3C, kMipOffset = 0x40;

constexpr uint32 GX2_RESFLAG_USAGE_COLOR_BUFFER = (1 << 1);
constexpr uint32 GX2_RESFLAG_USAGE_DEPTH_BUFFER = (1 << 2);
constexpr uint32 GX2_RESFLAG_USAGE_SCAN_BUFFER = (1 << 3);

uint32 Get(const uint8_t* t, uint32 off) {
    return (uint32(t[off]) << 24) | (uint32(t[off + 1]) << 16) | (uint32(t[off + 2]) << 8) | t[off + 3];
}
void Put(uint8_t* t, uint32 off, uint32 v) {
    t[off] = uint8_t(v >> 24);
    t[off + 1] = uint8_t(v >> 16);
    t[off + 2] = uint8_t(v >> 8);
    t[off + 3] = uint8_t(v);
}

void GX2CalculateSurfaceInfo(const uint8_t* surface, uint32 level, LatteAddrLib::AddrSurfaceInfo_OUT* pSurfOut)
{
    const uint32 resFlag = Get(surface, kResFlag);
    bool optimizeForDepthBuffer = (resFlag & GX2_RESFLAG_USAGE_DEPTH_BUFFER) != 0;
    bool optimizeForScanBuffer = (resFlag & GX2_RESFLAG_USAGE_SCAN_BUFFER) != 0;
    LatteAddrLib::GX2CalculateSurfaceInfo((Latte::E_GX2SURFFMT)Get(surface, kFormat), Get(surface, kWidth), Get(surface, kHeight), Get(surface, kDepth),
        (Latte::E_DIM)Get(surface, kDim), (Latte::E_GX2TILEMODE)Get(surface, kTileMode), Get(surface, kAA), level, pSurfOut, optimizeForDepthBuffer, optimizeForScanBuffer);
}

uint32 _CalculateLevels(uint32 resolution)
{
    uint32 x = 0x80000000;
    uint32 v = resolution;
    uint32 n = 0;
    while (!(v & x))
    {
        n++;
        if (n == 32)
            break;
        x >>= 1;
    }
    return 32 - n;
}

uint32 _GX2AdjustLevelCount(const uint8_t* surface)
{
    if (Get(surface, kNumLevels) <= 1)
        return 1;
    uint32 levels = std::max(_CalculateLevels(Get(surface, kWidth)), _CalculateLevels(Get(surface, kHeight)));
    if ((Latte::E_DIM)Get(surface, kDim) == Latte::E_DIM::DIM_3D)
        levels = std::max(levels, _CalculateLevels(Get(surface, kDepth)));
    return levels;
}

} // namespace

void CalcSurfaceSizeAndAlignment(uint8_t* surface)
{
    LatteAddrLib::AddrSurfaceInfo_OUT surfOut = { 0 };
    uint32 firstMipOffset = 0;
    bool changeTilemode = false;
    auto tileMode = [&] { return (Latte::E_GX2TILEMODE)Get(surface, kTileMode); };
    auto setTileMode = [&](Latte::E_GX2TILEMODE tm) { Put(surface, kTileMode, (uint32)tm); };
    auto swizzle = [&] { return Get(surface, kSwizzle); };
    auto setSwizzle = [&](uint32 v) { Put(surface, kSwizzle, v); };
    const auto dim = (Latte::E_DIM)Get(surface, kDim);
    const uint32 resFlag = Get(surface, kResFlag);
    const auto format = (Latte::E_GX2SURFFMT)Get(surface, kFormat);

    Latte::E_GX2TILEMODE lastTilemode = tileMode();
    bool hasTileMode32 = tileMode() == Latte::E_GX2TILEMODE::TM_32_SPECIAL;
    if (tileMode() == Latte::E_GX2TILEMODE::TM_LINEAR_GENERAL || hasTileMode32)
    {
        if (dim != Latte::E_DIM::DIM_1D || (resFlag & GX2_RESFLAG_USAGE_DEPTH_BUFFER) != 0 || Get(surface, kAA))
        {
            if (dim != Latte::E_DIM::DIM_3D || (resFlag & GX2_RESFLAG_USAGE_COLOR_BUFFER) != 0)
                setTileMode(Latte::E_GX2TILEMODE::TM_2D_TILED_THIN1);
            else
                setTileMode(Latte::E_GX2TILEMODE::TM_2D_TILED_THICK);
            changeTilemode = true;
        }
        else
        {
            setTileMode(Latte::E_GX2TILEMODE::TM_LINEAR_ALIGNED);
        }
        lastTilemode = tileMode();
    }

    if (Get(surface, kNumLevels) == 0)
        Put(surface, kNumLevels, 1);
    Put(surface, kNumLevels, std::min<uint32>(Get(surface, kNumLevels), _GX2AdjustLevelCount(surface)));
    const uint32 numLevels = Get(surface, kNumLevels);
    Put(surface, kMipOffset, 0);
    if (Latte::TM_IsMacroTiled(tileMode()))
        setSwizzle((swizzle() & 0xFF00FFFF) | 0xD0000);
    else
        setSwizzle(swizzle() & 0xFF00FFFF);
    // FIX 32
    uint32 fix32Mode;
    if (hasTileMode32)
    {
        if (Latte::IsCompressedFormat(format))
            fix32Mode = 2;
        else
            fix32Mode = 0;
    }
    else
    {
        fix32Mode = 0;
    }
    // setup levels
    uint32 prevSize = 0;
    for (uint32 level = 0; level < numLevels; ++level)
    {
        GX2CalculateSurfaceInfo(surface, level, &surfOut);
        if (level)
        {
            uint32 pad = 0;
            if (Latte::TM_IsMacroTiled(lastTilemode) && !Latte::TM_IsMacroTiled(surfOut.hwTileMode))
            {
                setSwizzle((swizzle() & 0xFF00FFFF) | (level << 16));
                lastTilemode = (Latte::E_GX2TILEMODE)surfOut.hwTileMode;
                if (level > 1)
                    pad = swizzle() & 0xFFFF;
            }
            pad += (surfOut.baseAlign - prevSize % surfOut.baseAlign) % surfOut.baseAlign;
            if (level == 1)
            {
                firstMipOffset = pad + prevSize;
            }
            else if (level > 1)
            {
                Put(surface, kMipOffset + (level - 1) * 4, pad + prevSize + Get(surface, kMipOffset + (level - 2) * 4));
            }
        }
        else
        {
            if (changeTilemode)
            {
                if (tileMode() != (Latte::E_GX2TILEMODE)surfOut.hwTileMode)
                {
                    setTileMode((Latte::E_GX2TILEMODE)surfOut.hwTileMode);
                    GX2CalculateSurfaceInfo(surface, 0, &surfOut);
                    if (!Latte::TM_IsMacroTiled(tileMode()))
                        setSwizzle(swizzle() & 0xFF00FFFF);
                    lastTilemode = tileMode();
                }
                if (Get(surface, kWidth) < (surfOut.pitchAlign << fix32Mode)
                    && Get(surface, kHeight) < (surfOut.heightAlign << fix32Mode))
                {
                    if (tileMode() == Latte::E_GX2TILEMODE::TM_2D_TILED_THICK)
                        setTileMode(Latte::E_GX2TILEMODE::TM_1D_TILED_THICK);
                    else
                        setTileMode(Latte::E_GX2TILEMODE::TM_1D_TILED_THIN1);
                    GX2CalculateSurfaceInfo(surface, 0, &surfOut);
                    setSwizzle(swizzle() & 0xFF00FFFF);
                    lastTilemode = tileMode();
                }
            }

            Put(surface, kImageSize, (uint32)(surfOut.surfSize));
            Put(surface, kAlignment, surfOut.baseAlign);
            Put(surface, kPitch, surfOut.pitch);
        }
        prevSize = (uint32)(surfOut.surfSize);
    }
    if (numLevels > 1)
        Put(surface, kMipSize, prevSize + Get(surface, kMipOffset + (numLevels - 2) * 4));
    else
        Put(surface, kMipSize, 0);
    Put(surface, kMipOffset, firstMipOffset);
    if (format == Latte::E_GX2SURFFMT::NV12_UNORM)
    {
        const uint32 alignment = Get(surface, kAlignment), imageSize = Get(surface, kImageSize);
        uint32 padding = (alignment - imageSize % alignment) % alignment;
        Put(surface, kMipOffset, padding + imageSize);
        Put(surface, kImageSize, Get(surface, kMipOffset) + (imageSize >> 1));
    }
}

} // namespace cemu_latte
