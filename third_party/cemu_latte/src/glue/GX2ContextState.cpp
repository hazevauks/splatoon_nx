// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0 (see ../../LICENSE.txt).
//
// See GX2ContextState.h. Area sizes and register lists are Cemu-nx 4b465cf5
// GX2_ContextState.cpp; the packets are those _GX2Context_CreateLoadDL and
// _GX2Context_WriteCmdRestoreState emit, written to a buffer.
#include "glue/GX2ContextState.h"

namespace cemu_latte {

namespace {

#define GPU7_REG_AREA_SIZE_CONFIG_REG	0xB00
#define GPU7_REG_AREA_SIZE_CONTEXT_REG	0x400
#define GPU7_REG_AREA_SIZE_ALU_CONST	0x800
#define GPU7_REG_AREA_SIZE_LOOP_CONST	0x60
#define GPU7_REG_AREA_SIZE_RESOURCE		0xD9E
#define GPU7_REG_AREA_SIZE_SAMPLER		0xA2 // (guessed)

#define _GX2_CALC_SHADOWMEM_NUM_U32(__v) (((((__v)*4)+0xFF)&~0xFF)/4)

constexpr uint32_t IT_CONTEXT_CONTROL = 0x28;
constexpr uint32_t IT_LOAD_CONFIG_REG = 0x60;
constexpr uint32_t IT_LOAD_CONTEXT_REG = 0x61;
constexpr uint32_t IT_LOAD_ALU_CONST = 0x62;
constexpr uint32_t IT_LOAD_LOOP_CONST = 0x64;
constexpr uint32_t IT_LOAD_RESOURCE = 0x65;
constexpr uint32_t IT_LOAD_SAMPLER = 0x66;

typedef struct
{
	uint32_t regOffset;
	uint32_t regCount;
}GX2RegLoadPktEntry_t;

GX2RegLoadPktEntry_t aluConst_loadPktEntries[1] = // base: 0xC000
{
	{0, 0x800},
};

GX2RegLoadPktEntry_t loopConst_loadPktEntries[1] = // base: 0xF880
{
	{0, 0x60},
};

GX2RegLoadPktEntry_t samplerReg_loadPktEntries[3] = // base: 0xF000
{
	{0, 0x36},
	{0x36, 0x36},
	{0x6C, 0x36},
};

GX2RegLoadPktEntry_t configReg_loadPktEntries[0xF] = // base: 0x2000
{
	{0x300, 0x6},
	{0x900, 0x48},
	{0x980, 0x48},
	{0xA00, 0x48},
	{0x310, 0xC},
	{0x542, 0x1},
	{0x235, 0x1},
	{0x232, 0x2},
	{0x23A, 0x1},
	{0x256, 0x1},
	{0x60C, 0x1},
	{0x5C5, 0x1},
	{0x2C8, 0x1},
	{0x363, 0x1},
	{0x404, 0x2}
};

GX2RegLoadPktEntry_t contextReg_loadPktEntries[0x2D] = // base: 0xA000
{
	{0x0, 0x2},
	{0x3, 0x3},
	{0xA, 0x4},
	{0x10, 0x38},
	{0x50, 0x34},
	{0x8E, 0x4},
	{0x94, 0x40},
	{0x100, 0x9},
	{0x10C, 0x3},
	{0x10F, 0x60},
	{0x185, 0xA},
	{0x191, 0x27},
	{0x1E0, 0x9},
	{0x200, 0x1},
	{0x202, 0x7},
	{0xE0, 0x20},
	{0x210, 0x29},
	{0x250, 0x34},
	{0x290, 0x1},
	{0x292, 0x2},
	{0x2A1, 0x1},
	{0x2A5, 0x1},
	{0x2A8, 0x2},
	{0x2AC, 0x3},
	{0x2CA, 0x1},
	{0x2CC, 0x1},
	{0x2CE, 0x1},
	{0x300, 0x9},
	{0x30C, 0x1},
	{0x312, 0x1},
	{0x316, 0x2},
	{0x343, 0x2},
	{0x349, 0x3},
	{0x34C, 0x2},
	{0x351, 0x1},
	{0x37E, 0x6},
	{0x2B4, 0x3},
	{0x2B8, 0x3},
	{0x2BC, 0x3},
	{0x2C0, 0x3},
	{0x2C8, 0x1},
	{0x29B, 0x1},
	{0x8C, 0x1},
	{0xD5, 0x1},
	{0x284, 0xC}
};

GX2RegLoadPktEntry_t resourceReg_loadPktEntries[9] = // base: 0xE000
{
	{0, 0x70},	// ps tex
	{0x380, 0x70},
	{0x460, 0x70}, // vs tex
	{0x7E0, 0x70},
	{0x8B9, 0x7},
	{0x8C0, 0x70},
	{0x930, 0x70}, // gs tex
	{0xCB0, 0x70},
	{0xD89, 0x7}
};

uint32_t pm4HeaderType3(uint32_t itCode, uint32_t dataDWordCount)
{
	return 0xC0000000 | ((dataDWordCount - 1) << 16) | (itCode << 8);
}

template <uint32_t N>
uint32_t* cmdLoad(uint32_t* out, uint32_t itCode, uint32_t areaAddr, uint32_t waitForIdle, const GX2RegLoadPktEntry_t (&entries)[N])
{
	*out++ = pm4HeaderType3(itCode, 2 + N * 2);
	*out++ = areaAddr;
	*out++ = waitForIdle;
	for (uint32_t i = 0; i < N; i++)
	{
		*out++ = entries[i].regOffset;
		*out++ = entries[i].regCount;
	}
	return out;
}

} // namespace

uint32_t BuildContextStateRestore(uint32_t stateAddr, uint32_t* out)
{
	uint32_t* p = out;
	// _GX2Context_CreateLoadDL: enable state shadowing
	*p++ = pm4HeaderType3(IT_CONTEXT_CONTROL, 2);
	*p++ = 0x80000077;
	*p++ = 0x80000077;
	// GX2HwContextState_t area layout
	uint32_t area = stateAddr;
	const uint32_t areaConfigReg = area; area += _GX2_CALC_SHADOWMEM_NUM_U32(GPU7_REG_AREA_SIZE_CONFIG_REG) * 4;
	const uint32_t areaContextReg = area; area += _GX2_CALC_SHADOWMEM_NUM_U32(GPU7_REG_AREA_SIZE_CONTEXT_REG) * 4;
	const uint32_t areaALUConst = area; area += _GX2_CALC_SHADOWMEM_NUM_U32(GPU7_REG_AREA_SIZE_ALU_CONST) * 4;
	const uint32_t areaLoopConst = area; area += _GX2_CALC_SHADOWMEM_NUM_U32(GPU7_REG_AREA_SIZE_LOOP_CONST) * 4;
	const uint32_t areaResource = area; area += _GX2_CALC_SHADOWMEM_NUM_U32(GPU7_REG_AREA_SIZE_RESOURCE) * 4;
	const uint32_t areaSampler = area;
	p = cmdLoad(p, IT_LOAD_CONFIG_REG, areaConfigReg, 0x80000000, configReg_loadPktEntries);
	p = cmdLoad(p, IT_LOAD_CONTEXT_REG, areaContextReg, 0, contextReg_loadPktEntries);
	p = cmdLoad(p, IT_LOAD_ALU_CONST, areaALUConst, 0, aluConst_loadPktEntries);
	p = cmdLoad(p, IT_LOAD_LOOP_CONST, areaLoopConst, 0, loopConst_loadPktEntries);
	p = cmdLoad(p, IT_LOAD_RESOURCE, areaResource, 0, resourceReg_loadPktEntries);
	p = cmdLoad(p, IT_LOAD_SAMPLER, areaSampler, 0, samplerReg_loadPktEntries);
	return uint32_t(p - out);
}

} // namespace cemu_latte
