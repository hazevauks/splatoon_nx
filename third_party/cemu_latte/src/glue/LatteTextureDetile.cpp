// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0 (see ../../LICENSE.txt).
//
// See LatteTextureDetile.h. The per-level setup (mip swizzle, level offset,
// per-level tile mode, address functions per tile mode) is
// LatteTextureLoader_begin and LatteTextureLoader_GetInput from Cemu-nx
// 4b465cf5 Cafe/HW/Latte/Core/LatteTextureLoader.cpp, minus the per-title
// linear pitch special case and the dumping/benchmark code.
#include "glue/LatteTextureDetile.h"

#include "Cafe/HW/Latte/Core/LatteConst.h"
#include "Cafe/HW/Latte/ISA/LatteReg.h"
#include "Cafe/HW/Latte/LatteAddrLib/LatteAddrLib.h"

#include <algorithm>
#include <cstring>

namespace cemu_latte {

namespace {

struct LevelSetup {
    Latte::E_HWTILEMODE tileMode;
    uint32 bpp, step, pitch, surfaceHeight, surfaceDepth;
    uint32 pipeSwizzle, bankSwizzle;
    uint64 inputAddr;   // guest address of the level
};

LevelSetup BeginLevel(const DetileSurface& s, uint32 mipIndex)
{
    const auto format = (Latte::E_GX2SURFFMT)s.format;
    const auto dim = (Latte::E_DIM)s.dim;
    const auto tileMode = (Latte::E_HWTILEMODE)s.tileMode;
    LevelSetup l{};
    l.bpp = Latte::GetFormatBits(format);
    l.step = Latte::IsCompressedFormat(format) ? 4 : 1;
    l.pipeSwizzle = (s.swizzle >> 8) & 1;
    l.bankSwizzle = (s.swizzle >> 9) & 3;
    uint32 physMipPtr = s.physMipAddr;
    const uint32 surfaceAA = 0;
    if (mipIndex > 0 && Latte::TM_IsMacroTiled(tileMode))
    {
        // separate swizzle from mip pointer if mip chain is not macro-tiled (and thus not swizzled)
        LatteAddrLib::AddrSurfaceInfo_OUT surfaceInfo;
        LatteAddrLib::GX2CalculateSurfaceInfo(format, s.width, s.height, s.depth, dim, Latte::MakeGX2TileMode(tileMode), surfaceAA, 1, &surfaceInfo);
        if (Latte::TM_IsMacroTiled(surfaceInfo.hwTileMode))
        {
            uint32 mipSwizzle = physMipPtr & 0x700;
            physMipPtr &= ~0x700;
            l.pipeSwizzle = (mipSwizzle >> 8) & 1;
            l.bankSwizzle = ((mipSwizzle >> 9) & 3);
        }
    }
    LatteAddrLib::AddrSurfaceInfo_OUT surfaceInfo;
    LatteAddrLib::GX2CalculateSurfaceInfo(format, s.width, s.height, s.depth, dim, Latte::MakeGX2TileMode(tileMode), surfaceAA, mipIndex, &surfaceInfo);
    const uint32 levelOffset = LatteAddrLib::CalculateMipOffset(format, s.width, s.height, s.depth, dim, tileMode, s.swizzle, surfaceAA, mipIndex);
    l.tileMode = surfaceInfo.hwTileMode;
    l.pitch = surfaceInfo.pitch;
    l.surfaceHeight = surfaceInfo.height;
    l.surfaceDepth = surfaceInfo.depth;
    l.inputAddr = mipIndex == 0 ? uint64(s.physAddr) : uint64(physMipPtr) + levelOffset;
    return l;
}

} // namespace

DetileLevelInfo GetDetileLevelInfo(const DetileSurface& s, uint32_t mipIndex)
{
    const auto format = (Latte::E_GX2SURFFMT)s.format;
    const uint32 step = Latte::IsCompressedFormat(format) ? 4 : 1;
    const uint32 width = std::max<uint32>(1, s.width >> mipIndex);
    const bool is1D = s.dim == (uint32)Latte::E_DIM::DIM_1D || s.dim == (uint32)Latte::E_DIM::DIM_1D_ARRAY;
    const uint32 height = is1D ? 1 : std::max<uint32>(1, s.height >> mipIndex);
    DetileLevelInfo info;
    info.blocksX = (width + step - 1) / step;
    info.blocksY = (height + step - 1) / step;
    info.bytesPerBlock = Latte::GetFormatBits(format) / 8;
    info.slices = s.dim == (uint32)Latte::E_DIM::DIM_3D ? std::max<uint32>(1, s.depth >> mipIndex) : std::max<uint32>(1, s.depth);
    return info;
}

void DetileLevel(const DetileSurface& s, uint32_t mipIndex, const uint8_t* memBase, uint64_t memSize, uint8_t* out)
{
    const DetileLevelInfo info = GetDetileLevelInfo(s, mipIndex);
    const LevelSetup l = BeginLevel(s, mipIndex);
    const uint32 bpb = info.bytesPerBlock;
    if (bpb == 0)
        return;
    const bool linear = l.tileMode == Latte::E_HWTILEMODE::TM_LINEAR_GENERAL || l.tileMode == Latte::E_HWTILEMODE::TM_LINEAR_ALIGNED;
    const bool micro = l.tileMode == Latte::E_HWTILEMODE::TM_1D_TILED_THIN1 || l.tileMode == Latte::E_HWTILEMODE::TM_1D_TILED_THICK;
    for (uint32 slice = 0; slice < info.slices; slice++)
    {
        LatteAddrLib::CachedSurfaceAddrInfo computeAddrInfo{};
        if (!linear && !micro)
            LatteAddrLib::SetupCachedSurfaceAddrInfo(&computeAddrInfo, slice, 0, l.bpp, l.pitch, l.surfaceHeight, s.depth, 1, l.tileMode, false, l.pipeSwizzle, l.bankSwizzle);
        uint8* row = out + uint64(slice) * info.blocksY * info.blocksX * bpb;
        for (uint32 y = 0; y < info.blocksY; y++)
        {
            for (uint32 x = 0; x < info.blocksX; x++)
            {
                uint32 offset;
                if (linear)
                    offset = LatteAddrLib::ComputeSurfaceAddrFromCoordLinear(x, y, slice, 0, l.bpp, l.pitch, l.surfaceHeight, l.surfaceDepth);
                else if (micro)
                    offset = LatteAddrLib::ComputeSurfaceAddrFromCoordMicroTiled(x, y, slice, l.bpp, l.pitch, l.surfaceHeight, l.tileMode, false);
                else
                    offset = LatteAddrLib::ComputeSurfaceAddrFromCoordMacroTiledCached(x, y, &computeAddrInfo);
                const uint64 src = l.inputAddr + offset;
                if (src + bpb <= memSize)
                    std::memcpy(row, memBase + src, bpb);
                row += bpb;
            }
        }
    }
}

} // namespace cemu_latte
