// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0 (see ../../LICENSE.txt).
//
// See GX2TextureRegs.h. GX2InitTextureRegs / _GX2SetTexture bodies follow
// Cemu-nx 4b465cf5 GX2_Texture.cpp; field access goes through explicit
// big-endian loads/stores at the GX2Texture / GX2Surface offsets instead of
// Cemu's betype members. GX2::GetSurfaceFormatSwapMode is SWAP_NONE for
// every format in Cemu (GX2_Surface.cpp), inlined below.
#include "glue/GX2TextureRegs.h"

#include "Cafe/HW/Latte/Core/LatteConst.h"
#include "Cafe/HW/Latte/ISA/LatteReg.h"

namespace cemu_latte {

namespace {

using namespace Latte;

// GX2Surface (+0x00) and GX2Texture field offsets.
constexpr uint32 kDim = 0x00, kWidth = 0x04, kHeight = 0x08, kDepth = 0x0C, kNumLevels = 0x10, kFormat = 0x14,
                 kAA = 0x18, kResFlag = 0x1C, kImagePtr = 0x24, kMipPtr = 0x2C, kTileMode = 0x30, kSwizzle = 0x34,
                 kPitch = 0x3C;
constexpr uint32 kViewFirstMip = 0x74, kViewNumMips = 0x78, kViewFirstSlice = 0x7C, kViewNumSlices = 0x80,
                 kCompSel = 0x84, kWord0 = 0x88, kWord1 = 0x8C, kWord4 = 0x90, kWord5 = 0x94, kWord6 = 0x98;

uint32 Get(const uint8_t* t, uint32 off) {
	return (uint32(t[off]) << 24) | (uint32(t[off + 1]) << 16) | (uint32(t[off + 2]) << 8) | t[off + 3];
}
void Put(uint8_t* t, uint32 off, uint32 v) {
	t[off] = uint8_t(v >> 24);
	t[off + 1] = uint8_t(v >> 16);
	t[off + 2] = uint8_t(v >> 8);
	t[off + 3] = uint8_t(v);
}

} // namespace

void InitTextureRegs(uint8_t* texture)
{
	// some values may not be zero
	if (Get(texture, kViewNumMips) == 0)
		Put(texture, kViewNumMips, 1);
	if (Get(texture, kViewNumSlices) == 0)
		Put(texture, kViewNumSlices, 1);

	if (Get(texture, kHeight) == 0)
		Put(texture, kHeight, 1);
	if (Get(texture, kDepth) == 0)
		Put(texture, kDepth, 1);
	if (Get(texture, kNumLevels) == 0)
		Put(texture, kNumLevels, 1);

	// texture parameters
	uint32 viewNumMips = Get(texture, kViewNumMips);
	uint32 viewNumSlices = Get(texture, kViewNumSlices);
	uint32 viewFirstMip = Get(texture, kViewFirstMip);
	uint32 viewFirstSlice = Get(texture, kViewFirstSlice);
	uint32 compSel = Get(texture, kCompSel);

	// surface parameters
	uint32 width = Get(texture, kWidth);
	uint32 height = Get(texture, kHeight);
	uint32 depth = Get(texture, kDepth);
	uint32 pitch = Get(texture, kPitch);
	Latte::E_GX2SURFFMT format = (Latte::E_GX2SURFFMT)Get(texture, kFormat);
	Latte::E_DIM dim = (Latte::E_DIM)Get(texture, kDim);
	Latte::E_GX2TILEMODE tileMode = (Latte::E_GX2TILEMODE)Get(texture, kTileMode);
	uint32 surfaceFlags = Get(texture, kResFlag);
	uint32 surfaceAA = Get(texture, kAA);

	// calculate register word 0
	Latte::E_HWFMT formatHw = Latte::GetHWFormat(format);

	Latte::LATTE_SQ_TEX_RESOURCE_WORD0_N newRegWord0;
	newRegWord0.set_DIM(dim);
	newRegWord0.set_TILE_MODE(Latte::MakeHWTileMode(tileMode));
	newRegWord0.set_TILE_TYPE((surfaceFlags&4) != 0);

	uint32 pixelPitch = pitch;
	if (Latte::IsCompressedFormat(formatHw))
		pixelPitch *= 4;

	if(pixelPitch == 0)
		newRegWord0.set_PITCH(0x7FF);
	else
		newRegWord0.set_PITCH((pixelPitch >> 3) - 1);

	if (width == 0)
		newRegWord0.set_WIDTH(0x1FFF);
	else
		newRegWord0.set_WIDTH(width - 1);

	Put(texture, kWord0, newRegWord0.getRawValue());

	// calculate register word 1
	Latte::LATTE_SQ_TEX_RESOURCE_WORD1_N newRegWord1;
	newRegWord1.set_HEIGHT(height - 1);

	if (dim == Latte::E_DIM::DIM_CUBEMAP)
	{
		newRegWord1.set_DEPTH((depth / 6) - 1);
	}
	else if (dim == E_DIM::DIM_3D ||
		dim == E_DIM::DIM_2D_ARRAY_MSAA ||
		dim == E_DIM::DIM_2D_ARRAY ||
		dim == E_DIM::DIM_1D_ARRAY)
	{
		newRegWord1.set_DEPTH(depth - 1);
	}
	else
	{
		newRegWord1.set_DEPTH(0);
	}
	newRegWord1.set_DATA_FORMAT(formatHw);
	Put(texture, kWord1, newRegWord1.getRawValue());

	// calculate register word 2
	LATTE_SQ_TEX_RESOURCE_WORD4_N newRegWord4;

	LATTE_SQ_TEX_RESOURCE_WORD4_N::E_FORMAT_COMP formatComp;
	if (HAS_FLAG(format, Latte::E_GX2SURFFMT::FMT_BIT_SIGNED))
		formatComp = LATTE_SQ_TEX_RESOURCE_WORD4_N::E_FORMAT_COMP::COMP_SIGNED;
	else
		formatComp = LATTE_SQ_TEX_RESOURCE_WORD4_N::E_FORMAT_COMP::COMP_UNSIGNED;
	newRegWord4.set_FORMAT_COMP_X(formatComp);
	newRegWord4.set_FORMAT_COMP_Y(formatComp);
	newRegWord4.set_FORMAT_COMP_Z(formatComp);
	newRegWord4.set_FORMAT_COMP_W(formatComp);

	if (HAS_FLAG(format, Latte::E_GX2SURFFMT::FMT_BIT_FLOAT))
		newRegWord4.set_NUM_FORM_ALL(LATTE_SQ_TEX_RESOURCE_WORD4_N::E_NUM_FORMAT_ALL::NUM_FORMAT_SCALED);
	else if (HAS_FLAG(format, Latte::E_GX2SURFFMT::FMT_BIT_INT))
		newRegWord4.set_NUM_FORM_ALL(LATTE_SQ_TEX_RESOURCE_WORD4_N::E_NUM_FORMAT_ALL::NUM_FORMAT_INT);
	else
		newRegWord4.set_NUM_FORM_ALL(LATTE_SQ_TEX_RESOURCE_WORD4_N::E_NUM_FORMAT_ALL::NUM_FORMAT_NORM);

	if (HAS_FLAG(format, Latte::E_GX2SURFFMT::FMT_BIT_SRGB))
		newRegWord4.set_FORCE_DEGAMMA(true);

	newRegWord4.set_ENDIAN_SWAP(Latte::E_ENDIAN_SWAP::SWAP_NONE); // GX2::GetSurfaceFormatSwapMode

	newRegWord4.set_REQUEST_SIZE(2);

	newRegWord4.set_DST_SEL_X((Latte::LATTE_SQ_TEX_RESOURCE_WORD4_N::E_SEL)((compSel >> 24) & 0x7));
	newRegWord4.set_DST_SEL_Y((Latte::LATTE_SQ_TEX_RESOURCE_WORD4_N::E_SEL)((compSel >> 16) & 0x7));
	newRegWord4.set_DST_SEL_Z((Latte::LATTE_SQ_TEX_RESOURCE_WORD4_N::E_SEL)((compSel >> 8) & 0x7));
	newRegWord4.set_DST_SEL_W((Latte::LATTE_SQ_TEX_RESOURCE_WORD4_N::E_SEL)((compSel >> 0) & 0x7));

	newRegWord4.set_BASE_LEVEL(viewFirstMip);
	Put(texture, kWord4, newRegWord4.getRawValue());

	// calculate register word 3
	LATTE_SQ_TEX_RESOURCE_WORD5_N newRegWord5;
	newRegWord5.set_LAST_LEVEL(viewFirstMip + viewNumMips - 1);
	newRegWord5.set_BASE_ARRAY(viewFirstSlice);
	newRegWord5.set_LAST_ARRAY(viewFirstSlice + viewNumSlices - 1);
	if (dim == Latte::E_DIM::DIM_CUBEMAP && ((depth / 6) - 1) != 0)
		newRegWord5.set_UKN_BIT_30(true);
	if(surfaceAA >= 1 && surfaceAA <= 3)
		newRegWord5.set_LAST_LEVEL(surfaceAA);
	Put(texture, kWord5, newRegWord5.getRawValue());
	// calculate register word 4
	LATTE_SQ_TEX_RESOURCE_WORD6_N newRegWord6;
	newRegWord6.set_MAX_ANISO(4);
	newRegWord6.set_PERF_MODULATION(7);
	newRegWord6.set_TYPE(Latte::LATTE_SQ_TEX_RESOURCE_WORD6_N::E_TYPE::VTX_VALID_TEXTURE);
	Put(texture, kWord6, newRegWord6.getRawValue());
}

void TextureResourceWords(const uint8_t* texture, uint32_t out[7])
{
	MPTR imagePtr = Get(texture, kImagePtr);
	MPTR mipPtr = Get(texture, kMipPtr);
	if (mipPtr == MPTR_NULL)
		mipPtr = imagePtr;

	uint32 swizzle = Get(texture, kSwizzle);

	if (Latte::TM_IsMacroTiled((Latte::E_GX2TILEMODE)Get(texture, kTileMode)))
	{
		uint32 swizzleStopLevel = (swizzle >> 16) & 0xFF;
		// combine swizzle with image ptr if base level is macro tiled
		if (swizzleStopLevel > 0)
			imagePtr ^= (swizzle & 0xFFFF);
		// combine swizzle with mip ptr if first mip (level 1) is macro tiled
		if (swizzleStopLevel > 1)
			mipPtr ^= (swizzle & 0xFFFF);
	}

	out[0] = Get(texture, kWord0);
	out[1] = Get(texture, kWord1);
	out[2] = imagePtr >> 8;   // guest address (Cemu: physical) of the base level
	out[3] = mipPtr >> 8;
	out[4] = Get(texture, kWord4);
	out[5] = Get(texture, kWord5);
	out[6] = Get(texture, kWord6);
}

} // namespace cemu_latte
