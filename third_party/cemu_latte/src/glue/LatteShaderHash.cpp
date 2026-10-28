// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0 (see ../../LICENSE.txt).
//
// See LatteShaderHash.h. Bodies follow Cemu-nx 4b465cf5 LatteShader.cpp
// line for line; only the inputs are parameters instead of globals.
#include "glue/LatteShaderHash.h"

#include "Cafe/HW/Latte/Core/LatteConst.h"
#include "Cafe/HW/Latte/ISA/LatteReg.h"
#include "Cafe/HW/Latte/ISA/RegDefines.h"

#include <bit>

namespace cemu_latte {

void CalcProgramHash(const uint32_t* programCode, uint32_t programSize, uint64_t& outputHash1, uint64_t& outputHash2)
{
	outputHash1 = 0;
	outputHash2 = 0;
	for (uint32 i = 0; i < programSize / 4; i++)
	{
		uint32 temp = programCode[i];
		outputHash1 += (uint64)temp;
		outputHash2 ^= (uint64)temp;
		outputHash1 = (outputHash1 << 3) | (outputHash1 >> 61);
		outputHash2 = (outputHash2 >> 7) | (outputHash2 << 57);
	}
}

uint64_t VertexBaseHash(const uint32_t* vsProgramCode, uint32_t vertexShaderSize, bool usesGeometryShader, uint64_t fetchShaderKey,
                        uint64_t psInputTableKey, const uint32_t* contextRegister)
{
	const LatteContextRegister& contextNew = *reinterpret_cast<const LatteContextRegister*>(contextRegister);
	uint64 vsHash1 = 0;
	uint64 vsHash2 = 0;
	CalcProgramHash(vsProgramCode, vertexShaderSize, vsHash1, vsHash2);
	uint64 vsHash = vsHash1 + vsHash2 + fetchShaderKey + psInputTableKey + (usesGeometryShader ? 0x1111ULL : 0ULL);

	uint32 tmp = contextNew.PA_CL_VTE_CNTL.getRawValue() ^ 0x43F;
	vsHash += tmp;

	auto primitiveType = contextNew.VGT_PRIMITIVE_TYPE.get_PRIMITIVE_MODE();
	if (primitiveType == Latte::LATTE_VGT_PRIMITIVE_TYPE::E_PRIMITIVE_TYPE::RECTS)
	{
		vsHash += 13ULL;
	}
	else if (primitiveType == Latte::LATTE_VGT_PRIMITIVE_TYPE::E_PRIMITIVE_TYPE::POINTS)
	{
		// required for Vulkan since we have to write the pointsize in the shader
		vsHash += 71ULL;
	}
	vsHash += (contextRegister[mmVGT_STRMOUT_EN] ? 21 : 0);
	// halfZ
	if (contextNew.PA_CL_CLIP_CNTL.get_DX_CLIP_SPACE_DEF())
		vsHash += 0x1537;
	return vsHash;
}

uint64_t PixelBaseHash(const uint32_t* psProgramCode, uint32_t pixelShaderSize, bool usesGeometryShader, uint64_t gsHash1,
                       uint64_t psInputTableKey)
{
	uint64 psHash1 = 0;
	uint64 psHash2 = 0;
	CalcProgramHash(psProgramCode, pixelShaderSize, psHash1, psHash2);
	return psHash1 + psHash2 + psInputTableKey + (usesGeometryShader ? gsHash1 : 0ULL);
}

uint64_t VertexAuxHash(uint32_t streamoutBufferWriteMask, const uint8_t* textureUnitList, uint32_t textureUnitListCount,
                       const uint32_t* contextRegisters)
{
	uint64 auxHash = 0;
	if (streamoutBufferWriteMask != 0)
	{
		// hash stride for streamout buffers
		for (uint32 i = 0; i < LATTE_NUM_STREAMOUT_BUFFER; i++)
		{
			if (!((streamoutBufferWriteMask >> i) & 1))
				continue;
			uint32 bufferStride = contextRegisters[mmVGT_STRMOUT_VTX_STRIDE_0 + i * 4];
			auxHash = std::rotl<uint64>(auxHash, 7);
			auxHash += (uint64)bufferStride;
		}
	}
	// textures can affect the shader. Either by their type (2D, 3D, cubemap) or by their format (float vs integer)
	uint64 auxHashTex = 0;
	for (uint8 i = 0; i < textureUnitListCount; i++)
	{
		uint8 t = textureUnitList[i];
		uint32 word4 = contextRegisters[Latte::REGADDR::SQ_TEX_RESOURCE_WORD0_N_VS + t * 7 + 4];
		if ((word4 & 0x300) == 0x100)
		{
			// integer format
			auxHashTex = std::rotl<uint64>(auxHashTex, 7);
			auxHashTex += 0x333;
		}
	}
	return auxHash + auxHashTex;
}

uint64_t PixelAuxHash(const uint8_t* textureUnitList, uint32_t textureUnitListCount, const uint32_t* contextRegisters)
{
	uint64 auxHash = 0;
	// CB_SHADER_MASK can remap pixel shader outputs
	auxHash = (auxHash >> 3) | (auxHash << 61);
	auxHash += (uint64)contextRegisters[mmCB_SHADER_MASK];
	// alpha test
	uint8 alphaTestFunc = contextRegisters[Latte::REGADDR::SX_ALPHA_TEST_CONTROL] & 0x7;
	uint8 alphaTestEnable = (contextRegisters[Latte::REGADDR::SX_ALPHA_TEST_CONTROL] >> 3) & 1;
	if (alphaTestEnable)
	{
		auxHash += (uint64)alphaTestFunc;
		auxHash = (auxHash >> 3) | (auxHash << 61);
		auxHash += 1;
	}
	// texture types (2D, 3D, cubemap etc.) affect the shader too
	for (uint8 i = 0; i < textureUnitListCount; i++)
	{
		uint8 t = textureUnitList[i];
		uint32 word0 = contextRegisters[Latte::REGADDR::SQ_TEX_RESOURCE_WORD0_N_PS + t * 7 + 0];
		uint32 dim = (word0 & 7);
		auxHash = (auxHash << 3) | (auxHash >> 61);
		auxHash += (uint64)dim;
	}
	return auxHash;
}

} // namespace cemu_latte
