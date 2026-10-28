// SPDX-License-Identifier: MIT
// Offline Latte shader translator: .lsh (tools/cemu_shader_cache.cpp) ->
// GLSL, using Cemu's decompiler (third_party/cemu_latte, MPL-2.0).
//
// For every extracted shader: load its register state into the GPU
// register file the decompiler reads, rebuild the PS input table (it
// shapes VS outputs too), parse the fetch shader (VS), decompile, write
// <name>.glsl. Next stages (uam -> DKSH, packing) consume these files.
//
// Usage: latte_translate <lsh dir> <glsl out dir> [--limit N]
#include "cemu_regmap.h"

#include "Cafe/HW/Latte/Core/FetchShader.h"
#include "Cafe/HW/Latte/Core/Latte.h"
#include "Cafe/HW/Latte/Core/LatteShader.h"
#include "Cafe/HW/Latte/LegacyShaderDecompiler/LatteDecompiler.h"
#include "Cafe/HW/Latte/Renderer/Renderer.h"
#include "glue/LatteShaderHash.h"
#include "util/helpers/StringBuf.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <vector>

// Globals the decompiler expects from the rest of Cemu.
LatteGPUState_t LatteGPUState;
static Renderer s_renderer(RendererAPI::Vulkan);
Renderer* g_renderer = &s_renderer;

void LatteShader_UpdatePSInputs(uint32* contextRegisters);

namespace {

/// Cemu emits GLSL with both an OpenGL and a Vulkan resource layout. uam
/// (deko3d) accepts neither as-is: OpenGL's default-block uniforms have no
/// buffer, Vulkan's `set =` qualifier does not exist in GL. deko3d binds
/// resources per stage, so the Vulkan layout minus its descriptor set is
/// exactly right; Vulkan's vertex/instance builtins get their GL names.
std::string MakeUamReady(std::string_view src) {
    std::string out;
    out.reserve(src.size() + 128);
    const size_t eol = src.find('\n');
    out.append(src.substr(0, eol + 1));   // #version must stay first
    out.append("#define VULKAN\n#define gl_VertexIndex gl_VertexID\n#define gl_InstanceIndex gl_InstanceID\n");
    std::string_view rest = src.substr(eol + 1);
    // "layout(set = <n>, binding = " and the macro form "layout(set = __vkSet, binding = "
    static const std::string_view kSetPrefix = "layout(set = ";
    for (size_t pos; (pos = rest.find(kSetPrefix)) != std::string_view::npos;) {
        const size_t comma = rest.find(", binding = ", pos);
        out.append(rest.substr(0, pos));
        out.append("layout(");
        if (comma == std::string_view::npos) {
            rest = rest.substr(pos + kSetPrefix.size());
            continue;
        }
        rest = rest.substr(comma + 2);   // keep "binding = ..."
    }
    out.append(rest);
    return out;
}

/// Runtime contract of one translated shader, written next to its GLSL as
/// <name>.meta (little-endian) and packed with the DKSH into shadercache.bin.
/// Everything is Cemu's *Vulkan* mapping, the layout MakeUamReady keeps.
///   'SNXM', u32 version 2, u32 type (0 VS, 1 GS, 2 PS), u64 base, u64 aux
///   u8 uniformMode, i8 ufBlockBinding,
///   i32 offsets {remapped, uniformRegister, count_uniformRegister,
///                alphaTestRef, pointSize, fragCoordScale,
///                windowSpaceToClipSpaceTransform, verticesPerInstance,
///                endOfBlock}, i32 texScale[18]
///   u32 n, n x {u8 isRegister, u8 kcacheBank, u16 0, u32 index, u32 mappedIndex}
///   i8 uniformBufferBinding[16]
///   u8 n, n x {u8 unit, i8 binding, u8 dim, u8 isInteger, u8 depthCompare,
///              u8 0, u16 samplerAssignment}
///   u16 n, n x {u8 semanticId, u8 location}        (vertex attributes)
///   u32 pixelColorOutputMask, u32 outputParameterMask, u32 streamoutWriteMask
void WriteMeta(const std::filesystem::path& path, uint32_t type, uint64_t base, uint64_t aux,
               const LatteDecompilerShader& s, const LatteDecompilerOutput_t& out) {
    std::ofstream f(path, std::ios::binary);
    auto put = [&](const auto& v) { f.write(reinterpret_cast<const char*>(&v), sizeof(v)); };
    const auto& off = out.uniformOffsetsVK;
    const auto& map = out.resourceMappingVK;
    f.write("SNXM", 4);
    put(uint32_t(2));
    put(type);
    put(base);
    put(aux);
    put(uint8_t(s.uniformMode));
    put(int8_t(map.uniformVarsBufferBindingPoint));
    for (int32_t v : {off.offset_remapped, off.offset_uniformRegister, off.count_uniformRegister, off.offset_alphaTestRef,
                      off.offset_pointSize, off.offset_fragCoordScale, off.offset_windowSpaceToClipSpaceTransform,
                      off.offset_verticesPerInstance, off.offset_endOfBlock})
        put(v);
    for (int32_t v : off.offset_texScale) put(v);
    put(uint32_t(s.list_remappedUniformEntries.size()));
    for (const auto& e : s.list_remappedUniformEntries) {
        put(uint8_t(e.isRegister));
        put(uint8_t(e.kcacheBankId));
        put(uint16_t(0));
        put(uint32_t(e.index));
        put(uint32_t(e.mappedIndex));
    }
    for (int8_t b : map.uniformBuffersBindingPoint) put(b);
    put(uint8_t(s.textureUnitListCount));
    for (uint32_t i = 0; i < s.textureUnitListCount; ++i) {
        const uint8_t unit = s.textureUnitList[i];
        put(unit);
        put(int8_t(map.textureUnitToBindingPoint[unit]));
        put(uint8_t(s.textureUnitDim[unit]));
        put(uint8_t(s.textureIsIntegerFormat[unit]));
        put(uint8_t(s.textureUsesDepthCompare[unit]));
        put(uint8_t(0));
        put(uint16_t(s.textureUnitSamplerAssignment[unit]));
    }
    uint16_t attribs = 0;
    for (int8_t loc : map.attributeMapping) attribs += loc >= 0;
    put(attribs);
    for (uint32_t sem = 0; sem < LATTE_NUM_MAX_ATTRIBUTE_LOCATIONS; ++sem) {
        if (map.attributeMapping[sem] < 0) continue;
        put(uint8_t(sem));
        put(uint8_t(map.attributeMapping[sem]));
    }
    put(uint32_t(s.pixelColorOutputMask));
    put(uint32_t(s.outputParameterMask));
    put(uint32_t(s.streamoutBufferWriteMask.to_ulong()));
}

struct LshFile {
    uint32_t type = 0;   // 0 VS, 1 GS, 2 PS
    uint64_t base = 0, aux = 0;
    uint32_t flags = 0;
    std::vector<uint32_t> regs;
    std::vector<uint8_t> programs[3];   // by kind: 0 fetch, 1 main, 2 gs copy
};

bool LoadLsh(const std::filesystem::path& path, LshFile& f) {
    std::ifstream in(path, std::ios::binary);
    std::vector<uint8_t> d{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    size_t pos = 0;
    auto take = [&](void* out, size_t n) {
        if (pos + n > d.size()) return false;
        std::memcpy(out, d.data() + pos, n);
        pos += n;
        return true;
    };
    char magic[4];
    uint32_t version = 0, nregs = 0, nprog = 0;
    if (!take(magic, 4) || std::memcmp(magic, "SNXL", 4) != 0 || !take(&version, 4) || version != 1) return false;
    if (!take(&f.type, 4) || !take(&f.base, 8) || !take(&f.aux, 8) || !take(&f.flags, 4) || !take(&nregs, 4))
        return false;
    if (nregs != splatnx::latte::kNumRegs) return false;
    f.regs.resize(nregs);
    if (!take(f.regs.data(), nregs * 4) || !take(&nprog, 4)) return false;
    for (uint32_t i = 0; i < nprog; ++i) {
        uint32_t kind = 0, size = 0;
        if (!take(&kind, 4) || !take(&size, 4) || kind > 2) return false;
        f.programs[kind].resize(size);
        if (!take(f.programs[kind].data(), size)) return false;
    }
    return pos == d.size();
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: %s <lsh dir> <glsl out dir> [--limit N]\n", argv[0]);
        return 2;
    }
    size_t limit = SIZE_MAX;
    if (argc == 5 && std::strcmp(argv[3], "--limit") == 0) limit = std::strtoull(argv[4], nullptr, 10);
    const std::filesystem::path in_dir = argv[1], out_dir = argv[2];
    std::filesystem::create_directories(out_dir);

    std::vector<std::filesystem::path> files;
    for (const auto& e : std::filesystem::directory_iterator(in_dir))
        if (e.path().extension() == ".lsh") files.push_back(e.path());
    std::sort(files.begin(), files.end());
    if (files.size() > limit) files.resize(limit);

    size_t ok[3] = {}, failed[3] = {}, bad_files = 0;
    size_t base_match = 0, aux_match = 0, hashed = 0;   // Cemu identity, recomputed like the runtime
    const auto t0 = std::chrono::steady_clock::now();
    const bool verbose = std::getenv("LATTE_TRANSLATE_VERBOSE") != nullptr;
    for (const auto& path : files) {
        if (verbose) std::fprintf(stderr, "%s\n", path.filename().string().c_str());
        LshFile f;
        if (!LoadLsh(path, f) || f.type > 2) {
            ++bad_files;
            continue;
        }
        // Fresh register file per shader: only the compacted state is known.
        std::memset(LatteGPUState.contextRegister, 0, sizeof(LatteGPUState.contextRegister));
        splatnx::latte::ExpandRegisters(f.regs.data(), LatteGPUState.contextRegister);
        uint32* regs = LatteGPUState.contextRegister;
        LatteShader_UpdatePSInputs(regs);

        LatteDecompilerOptions options;
        options.usesGeometryShader = f.type != 1 && f.flags != 0;
        options.strictMul = true;   // Cemu's default for Splatoon (shader pack: accurate_shader_mul)
        LatteDecompilerOutput_t out{};
        std::vector<uint8_t>& main_prog = f.programs[1];
        if (main_prog.empty()) {
            ++failed[f.type];
            continue;
        }
        uint64_t base_hash = 0;
        const uint64_t ps_key = LatteSHRC_GetPSInputTable()->key;
        if (f.type == 0) {
            std::vector<uint8_t>& fs = f.programs[0];
            const auto fs_hash = LatteFetchShader::CalculateCacheHash(fs.data(), uint32(fs.size()));
            LatteFetchShader* fetch = LatteFetchShader::FindInCacheByHash(fs_hash);
            if (!fetch)
                fetch = LatteShaderRecompiler_createFetchShader(fs_hash, regs, reinterpret_cast<uint32*>(fs.data()),
                                                                uint32(fs.size()));
            LatteDecompiler_DecompileVertexShader(f.base, regs, main_prog.data(), uint32(main_prog.size()), fetch, options,
                                                  &out);
            base_hash = cemu_latte::VertexBaseHash(reinterpret_cast<const uint32_t*>(main_prog.data()),
                                                   uint32(main_prog.size()), options.usesGeometryShader, fetch->key,
                                                   ps_key, regs);
        } else if (f.type == 2) {
            LatteDecompiler_DecompilePixelShader(f.base, regs, main_prog.data(), uint32(main_prog.size()), options, &out);
            base_hash = cemu_latte::PixelBaseHash(reinterpret_cast<const uint32_t*>(main_prog.data()),
                                                  uint32(main_prog.size()), options.usesGeometryShader, 0, ps_key);
        } else {
            LatteDecompiler_DecompileGeometryShader(f.base, regs, main_prog.data(), uint32(main_prog.size()),
                                                    f.programs[2].data(), uint32(f.programs[2].size()), f.flags,
                                                    options, &out);
        }
        LatteDecompilerShader* shader = out.shader;
        if (!shader || shader->hasError || !shader->strBuf_shaderSource) {
            if (failed[f.type]++ < 3)
                std::fprintf(stderr, "%s: %s\n", path.filename().string().c_str(),
                             !shader ? "no shader" : shader->hasError ? "decompiler error" : "no source");
            continue;
        }
        // The meta carries the identity the runtime recomputes (gfx/latte/
        // shader_identity.h). For Cemu-cache input it equals the stored one
        // (checked here); harvested .lsh files store aux 0 = unknown.
        uint64_t aux_hash = f.aux;
        if (f.type != 1) {
            aux_hash = f.type == 0 ? cemu_latte::VertexAuxHash(uint32_t(shader->streamoutBufferWriteMask.to_ulong()),
                                                               shader->textureUnitList, shader->textureUnitListCount,
                                                               regs)
                                   : cemu_latte::PixelAuxHash(shader->textureUnitList, shader->textureUnitListCount,
                                                              regs);
            ++hashed;
            base_match += base_hash == f.base;
            aux_match += aux_hash == f.aux;
        } else {
            base_hash = f.base;
        }
        const std::string source = MakeUamReady({shader->strBuf_shaderSource->c_str(), shader->strBuf_shaderSource->getLen()});
        std::ofstream glsl(out_dir / path.filename().replace_extension(".glsl"), std::ios::binary);
        glsl.write(source.data(), std::streamsize(source.size()));
        WriteMeta(out_dir / path.filename().replace_extension(".meta"), f.type, base_hash, aux_hash, *shader, out);
        ++ok[f.type];
    }
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::printf("vertex %zu ok / %zu failed, geometry %zu / %zu, pixel %zu / %zu, unreadable %zu (%.1f s)\n", ok[0],
                failed[0], ok[1], failed[1], ok[2], failed[2], bad_files, secs);
    std::printf("Cemu identity reproduced: base hash %zu / %zu, aux hash %zu / %zu\n", base_match, hashed, aux_match,
                hashed);
    return (failed[0] + failed[1] + failed[2] + bad_files) ? 1 : 0;
}
