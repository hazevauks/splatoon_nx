// SPDX-License-Identifier: MIT
// See shader_identity.h. Built inside splatnx_cemu_latte with Cemu's headers
// and the tools/latte/shim stand-ins.
#include "gfx/latte/shader_identity.h"

#include "latte/cemu_regmap.h"

#include "Cafe/HW/Latte/Core/FetchShader.h"
#include "Cafe/HW/Latte/Core/Latte.h"
#include "Cafe/HW/Latte/Core/LatteShader.h"
#include "Cafe/HW/Latte/ISA/RegDefines.h"
#include "Cafe/HW/Latte/Renderer/Renderer.h"
#include "glue/GX2FetchShaderGen.h"
#include "glue/GX2TextureRegs.h"
#include "glue/LatteShaderHash.h"

// Globals Cemu's fetch-shader parser expects. Vulkan: the offline cache was
// translated with that resource mapping (see tools/latte/latte_translate.cpp).
LatteGPUState_t LatteGPUState;
static Renderer s_renderer(RendererAPI::Vulkan);
Renderer* g_renderer = &s_renderer;

void LatteShader_UpdatePSInputs(uint32* contextRegisters);

namespace splatnx::gfx::latte {

namespace {
struct Program {
    const uint32_t* code = nullptr;
    uint32_t size = 0;
};

/// SQ_PGM_START_x holds address >> 8, the next register size >> 3.
Program ProgramAt(const uint32_t* regs, uint32_t start_reg, const uint8_t* mem) {
    const uint32_t addr = regs[start_reg] << 8, size = regs[start_reg + 1] << 3;
    if (!addr || !size) return {};
    return {reinterpret_cast<const uint32_t*>(mem + addr), size};
}
} // namespace

BaseHashes ComputeBaseHashes(const uint32_t* regs, const uint8_t* mem) {
    BaseHashes h;
    const Program vs = ProgramAt(regs, mmSQ_PGM_START_VS, mem);
    const Program ps = ProgramAt(regs, mmSQ_PGM_START_PS, mem);
    const Program fs = ProgramAt(regs, mmSQ_PGM_START_FS, mem);
    if (!vs.code || !ps.code || !fs.code) return h;

    auto* mutable_regs = const_cast<uint32*>(regs);   // Cemu's API is not const-correct; nothing is written
    LatteShader_UpdatePSInputs(mutable_regs);
    h.ps_input_key = LatteSHRC_GetPSInputTable()->key;

    const auto fs_hash = LatteFetchShader::CalculateCacheHash(const_cast<uint32_t*>(fs.code), fs.size);
    LatteFetchShader* fetch = LatteFetchShader::FindInCacheByHash(fs_hash);
    if (!fetch)
        fetch = LatteShaderRecompiler_createFetchShader(fs_hash, mutable_regs, const_cast<uint32*>(fs.code), fs.size);
    h.fetch_key = fetch->key;

    uint64_t a = 0, b = 0;
    cemu_latte::CalcProgramHash(vs.code, vs.size, a, b);
    h.vs_program = a + b;
    cemu_latte::CalcProgramHash(ps.code, ps.size, a, b);
    h.ps_program = a + b;
    // Splatoon never uses geometry shaders (none in its Cemu cache).
    h.vertex = cemu_latte::VertexBaseHash(vs.code, vs.size, false, h.fetch_key, h.ps_input_key, regs);
    h.pixel = cemu_latte::PixelBaseHash(ps.code, ps.size, false, 0, h.ps_input_key);
    h.ok = true;
    return h;
}

uint64_t VertexAuxHash(uint32_t streamout_write_mask, std::span<const uint8_t> texture_units, const uint32_t* regs) {
    return cemu_latte::VertexAuxHash(streamout_write_mask, texture_units.data(), uint32_t(texture_units.size()), regs);
}

uint64_t PixelAuxHash(std::span<const uint8_t> texture_units, const uint32_t* regs) {
    return cemu_latte::PixelAuxHash(texture_units.data(), uint32_t(texture_units.size()), regs);
}

uint32_t FetchShaderSize(uint32_t attribute_count) { return cemu_latte::FetchShaderSize(attribute_count); }

uint32_t BuildFetchShader(uint8_t* program_out, uint32_t attribute_count, const uint8_t* attribute_descriptions,
                          uint32_t& divisor_count, uint32_t divisors[2]) {
    return cemu_latte::BuildFetchShader(program_out, attribute_count, attribute_descriptions, divisor_count, divisors);
}

uint32_t FetchShaderResources() { return cemu_latte::FetchShaderResources(); }

void InitTextureRegs(uint8_t* texture) { cemu_latte::InitTextureRegs(texture); }
void TextureResourceWords(const uint8_t* texture, uint32_t out[7]) { cemu_latte::TextureResourceWords(texture, out); }

void CompactRegisters(const uint32_t* regs, uint32_t* out) {
    for (const auto& r : splatnx::latte::kRegMap)
        for (uint32_t i = 0; i < r.count; ++i) *out++ = regs[r.addr + i];
}

} // namespace splatnx::gfx::latte
