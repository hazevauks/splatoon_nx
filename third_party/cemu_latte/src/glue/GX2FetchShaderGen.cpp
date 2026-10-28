// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0 (see ../../LICENSE.txt).
//
// GX2InitFetchShaderEx's code generator: the R600 fetch shader program GX2
// builds from the game's attribute descriptions. Excerpted from Cemu-nx
// 4b465cf5 Cafe/OS/libs/gx2/GX2_Shader.cpp (_writeFetchShaderCFCode,
// _writeFetchShaderVTXCode, size calculation), with the GX2FetchShader
// struct replaced by an explicit divisor table so the caller owns the guest
// structure. The program must be the real one: shader identity (fetch-shader
// key) and the decompiled vertex shaders' attribute layout are derived from it.
#include "glue/GX2FetchShaderGen.h"

#include "Cafe/HW/Latte/Core/LatteConst.h"
#include "Cafe/HW/Latte/ISA/LatteInstructions.h"
#include "Cafe/HW/Latte/ISA/LatteReg.h"

namespace cemu_latte {

namespace {

using namespace Latte;

LatteConst::VertexFetchEndianMode _getVtxFormatEndianSwapDefault(uint32 vertexFormat)
{
	switch (vertexFormat)
	{
	case 0:
	case 1:
	case 4:
	case 10:
		return LatteConst::VertexFetchEndianMode::SWAP_NONE; // 0
	case 2:
	case 3:
	case 7:
	case 8:
	case 14:
	case 15:
		return LatteConst::VertexFetchEndianMode::SWAP_U16; // 1
	case 5:
	case 6:
	case 9:
	case 11:
	case 12:
	case 13:
	case 16:
	case 17:
	case 18:
	case 19:
		return LatteConst::VertexFetchEndianMode::SWAP_U32; // 2
	default:
		break;
	}
	return LatteConst::VertexFetchEndianMode::SWAP_NONE;
}

const uint32 rawFormatToFetchFormat[] =
{
	1, 2, 5, 6,
	7, 0xD, 0xE, 0xF,
	0x10, 0x16, 0x1A, 0x19,
	0x1D, 0x1E, 0x1F, 0x20,
	0x2F, 0x30, 0x22, 0x23,
};

uint32 BE(const uint8_t* p) { return (uint32(p[0]) << 24) | (uint32(p[1]) << 16) | (uint32(p[2]) << 8) | p[3]; }

// calculate size of CF program subpart, includes alignment padding for clause instructions
size_t _calcFetchShaderCFCodeSize(uint32 attributeCount)
{
	uint32 numCFInstructions = ((attributeCount + 15) / 16) + 1; // one VTX clause can have up to 16 instructions + final CF instruction is RETURN
	size_t cfSize = numCFInstructions * 8;
	cfSize = (cfSize + 0xF) & ~0xF; // pad to 16 byte alignment
	return cfSize;
}

size_t _calcFetchShaderClauseCodeSize(uint32 attributeCount)
{
	uint32 numClauseInstructions = attributeCount;
	size_t clauseSize = numClauseInstructions * 16;
	return clauseSize;
}

void _writeFetchShaderCFCode(void* programBufferOut, uint32 attributeCount)
{
	LatteCFInstruction* cfInstructionWriter = (LatteCFInstruction*)programBufferOut;
	uint32 attributeIndex = 0;
	uint32 cfSize = (uint32)_calcFetchShaderCFCodeSize(attributeCount);
	while (attributeIndex < attributeCount)
	{
		LatteCFInstruction_DEFAULT defaultInstr;
		defaultInstr.setField_Opcode(LatteCFInstruction::INST_VTX_TC);
		defaultInstr.setField_COUNT(std::min(attributeCount - attributeIndex, 16u));
		defaultInstr.setField_ADDR(cfSize + attributeIndex*16);
		memcpy(cfInstructionWriter, &defaultInstr, sizeof(LatteCFInstruction));
		attributeIndex += 16;
		cfInstructionWriter++;
	}
	// write RETURN instruction
	LatteCFInstruction_DEFAULT returnInstr;
	returnInstr.setField_Opcode(LatteCFInstruction::INST_RETURN);
	returnInstr.setField_BARRIER(true);
	memcpy(cfInstructionWriter, &returnInstr, sizeof(LatteCFInstruction));
}

// attributeDescription: guest GX2AttribDescription array (0x20 bytes each, big-endian):
// +0 location, +4 buffer, +8 offset, +C format, +10 indexType, +14 aluDivisor, +18 destSel, +1C endianSwap
void _writeFetchShaderVTXCode(void* programOut, uint32 attributeCount, const uint8_t* attributeDescription, uint32& divisorCount, uint32* divisors)
{
	uint8* writePtr = (uint8*)programOut;
	// one instruction per attribute (hardcoded into _writeFetchShaderCFCode)
	for (uint32 i = 0; i < attributeCount; i++)
	{
		const uint8_t* desc = attributeDescription + i * 0x20;
		uint32 attrFormat = BE(desc + 0x0C);
		uint32 attrDestSel = BE(desc + 0x18);
		uint32 attrLocation = BE(desc + 0x00);
		uint32 attrBufferId = BE(desc + 0x04);
		uint32 attrIndexType = BE(desc + 0x10);
		uint32 attrAluDivisor = BE(desc + 0x14);
		uint32 attrOffset = BE(desc + 0x08);

		LatteConst::VertexFetchEndianMode endianSwap = (LatteConst::VertexFetchEndianMode)BE(desc + 0x1C);
		if (endianSwap == LatteConst::VertexFetchEndianMode::SWAP_DEFAULT) // use per-format default
			endianSwap = _getVtxFormatEndianSwapDefault(attrFormat & 0x3F);

		uint32 srcSelX = 0; // this field is used to store the divisor index/mode (0 -> per-vertex index, 1 -> alu divisor 0, 2 -> alu divisor 1, 3 -> per-instance index)
		if (attrIndexType == 0)
		{
			srcSelX = 0; // increase index per vertex
		}
		else if (attrIndexType == 1)
		{
			// instance based index
			if (attrAluDivisor == 1)
			{
				// special encoding if alu divisor is 1
				srcSelX = 3;
			}
			else
			{
				// store alu divisor in divisor table (up to two entries)
				bool divisorFound = false;
				for (uint32 d = 0; d < divisorCount; d++)
				{
					if (divisors[d] == attrAluDivisor)
					{
						srcSelX = d != 0 ? 2 : 1;
						divisorFound = true;
						break;
					}
				}
				if (divisorFound == false && divisorCount < 2)
				{
					// add new divisor
					srcSelX = divisorCount != 0 ? 2 : 1;
					divisors[divisorCount] = attrAluDivisor;
					divisorCount++;
				}
			}
		}

		// convert attribute format to fetch format
		uint32 fetchFormat = rawFormatToFetchFormat[(attrFormat & 0x3F) % 20] & 0x3F;

		uint32 nfa = 0;
		if ((attrFormat & 0x800) != 0)
			nfa = 2;
		else if ((attrFormat & 0x100) != 0)
			nfa = 1;
		else
			nfa = 0;

		LatteClauseInstruction_VTX vtxInstruction;
		vtxInstruction.setField_VTX_INST(LatteClauseInstruction_VTX::VTX_INST::_VTX_INST_SEMANTIC);
		vtxInstruction.setFieldSEM_SEMANTIC_ID(attrLocation&0xFF);
		vtxInstruction.setField_BUFFER_ID(attrBufferId + 0xA0);
		vtxInstruction.setField_FETCH_TYPE((LatteConst::VertexFetchType2)attrIndexType);
		vtxInstruction.setField_SRC_SEL_X((LatteClauseInstruction_VTX::SRC_SEL)srcSelX);
		vtxInstruction.setField_DATA_FORMAT((Latte::E_HWFMT)fetchFormat);
		vtxInstruction.setField_NUM_FORMAT_ALL((LatteClauseInstruction_VTX::NUM_FORMAT_ALL)nfa);
		vtxInstruction.setField_OFFSET(attrOffset);
		if ((attrFormat & 0x200) != 0)
			vtxInstruction.setField_FORMAT_COMP_ALL(LatteClauseInstruction_VTX::FORMAT_COMP::COMP_SIGNED);
		vtxInstruction.setField_ENDIAN_SWAP((LatteConst::VertexFetchEndianMode)endianSwap);
		vtxInstruction.setField_DST_SEL(0, (LatteClauseInstruction_VTX::DST_SEL)((attrDestSel >> 24) & 0x7));
		vtxInstruction.setField_DST_SEL(1, (LatteClauseInstruction_VTX::DST_SEL)((attrDestSel >> 16) & 0x7));
		vtxInstruction.setField_DST_SEL(2, (LatteClauseInstruction_VTX::DST_SEL)((attrDestSel >> 8) & 0x7));
		vtxInstruction.setField_DST_SEL(3, (LatteClauseInstruction_VTX::DST_SEL)((attrDestSel >> 0) & 0x7));

		memcpy(writePtr, &vtxInstruction, 16);
		writePtr += 16;
	}
}

} // namespace

uint32_t FetchShaderSize(uint32_t attributeCount)
{
	return (uint32)(_calcFetchShaderCFCodeSize(attributeCount) + _calcFetchShaderClauseCodeSize(attributeCount));
}

uint32_t BuildFetchShader(uint8_t* programOut, uint32_t attributeCount, const uint8_t* attributeDescriptions,
                          uint32_t& divisorCount, uint32_t divisors[2])
{
	/*
		Fetch shader program:
		[CF_PROGRAM]
		[Last CF instruction: 0x0 0x8A000000 (INST_RETURN)]
		[PAD_TO_16_ALIGNMENT]
		[CLAUSES]
	*/
	divisorCount = 0;
	uint8* shaderOutput = programOut;
	memset(shaderOutput, 0, FetchShaderSize(attributeCount));
	_writeFetchShaderCFCode(shaderOutput, attributeCount);
	shaderOutput += _calcFetchShaderCFCodeSize(attributeCount);
	_writeFetchShaderVTXCode(shaderOutput, attributeCount, attributeDescriptions, divisorCount, divisors);
	shaderOutput += _calcFetchShaderClauseCodeSize(attributeCount);
	return (uint32)(shaderOutput - programOut);
}

uint32_t FetchShaderResources()
{
	return Latte::LATTE_SQ_PGM_RESOURCES_FS().set_NUM_GPRS(2).getRawValue(); // todo - affected by tesselation params?
}

} // namespace cemu_latte
