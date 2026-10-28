// SPDX-License-Identifier: MIT
// DkRenderer texture path: SQ_TEX_RESOURCE/SAMPLER registers -> deko3d images,
// image/sampler descriptors and texture handles.
//
//   * Guest textures are detiled on the CPU (gfx/latte/texture_info.h, Cemu's
//     AddrLib) into the upload ring and copied into images in a bump-allocated
//     texture pool. When the pool or the descriptor heap is full everything is
//     dropped and rebuilt on demand (after waiting for the GPU).
//   * A texture whose address is a render target the game drew into samples
//     that render target image directly (its guest memory was never written).
//   * GX2Invalidate(TEXTURE) marks overlapping textures dirty; they are
//     re-uploaded on next use only if their level 0 data actually changed.
#include "gfx/deko/dk_renderer.h"

#include "common/log.h"
#include "gfx/gx2/gx2_formats.h"
#include "os/memory/guest_memory.h"

#include <algorithm>
#include <cstring>

namespace splatnx::gfx {

using namespace gx2;
using namespace gx2::pm4;

namespace {

constexpr uint32_t kTexturePoolSize = 512u << 20;

uint32_t AlignUp(uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); }

DkMemBlock MakeMemBlock(DkDevice dev, uint32_t size, uint32_t flags) {
    DkMemBlockMaker maker;
    dkMemBlockMakerDefaults(&maker, dev, AlignUp(size, DK_MEMBLOCK_ALIGNMENT));
    maker.flags = flags;
    return dkMemBlockCreate(&maker);
}

uint64_t Fnv(const void* data, size_t size, uint64_t h = 0xcbf29ce484222325ull) {
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < size; ++i) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

/// Fast content hash of guest data (texture invalidation checks).
uint64_t HashGuest(const uint8_t* p, uint64_t size) {
    uint64_t h = 0x9E3779B97F4A7C15ull ^ size;
    const uint64_t words = size / 8;
    for (uint64_t i = 0; i < words; ++i) {
        uint64_t v;
        std::memcpy(&v, p + i * 8, 8);
        h = (h ^ v) * 0x100000001b3ull;
        h ^= h >> 29;
    }
    return h;
}

DkImageType ImageTypeFor(uint32_t dim) {
    switch (dim) {
    case 0: return DkImageType_1D;
    case 2: return DkImageType_3D;
    case 3: return DkImageType_CubemapArray;   // the shaders declare samplerCubeArray
    case 4: return DkImageType_1DArray;
    case 5: case 7: return DkImageType_2DArray;
    default: return DkImageType_2D;
    }
}

/// Packed 16-bit formats whose bit layout has no exact deko3d match: expanded
/// to RGBA8 (bit layouts as Cemu's texture decoders read them).
bool IsExpanded(uint32_t gx2_format) {
    switch (gx2_format & 0x3F) {
    case 0x02: case 0x08: case 0x0A: case 0x0B: case 0x0C: return true;
    default: return false;
    }
}

/// n-bit channel (n = 1 or 4..6) to 8 bits, replicating the high bits.
uint8_t Expand(uint32_t v, uint32_t n) { return uint8_t(n == 1 ? (v ? 255 : 0) : (v << (8 - n)) | (v >> (2 * n - 8))); }

void ExpandToRgba8(uint32_t gx2_format, const uint8_t* in, uint8_t* out, uint64_t texels) {
    const uint32_t f = gx2_format & 0x3F;
    for (uint64_t i = 0; i < texels; ++i, out += 4) {
        uint32_t r = 0, g = 0, b = 0, a = 255;
        if (f == 0x02) {   // R4_G4: R high nibble, G low
            const uint8_t v = in[i];
            r = Expand(v >> 4, 4), g = Expand(v & 0xF, 4), b = 0;
        } else {
            const uint32_t v = uint32_t(in[i * 2]) | (uint32_t(in[i * 2 + 1]) << 8);
            switch (f) {
            case 0x08: r = Expand(v >> 11, 5), g = Expand((v >> 5) & 0x3F, 6), b = Expand(v & 0x1F, 5); break;
            case 0x0A: r = Expand(v & 0x1F, 5), g = Expand((v >> 5) & 0x1F, 5), b = Expand((v >> 10) & 0x1F, 5),
                       a = Expand(v >> 15, 1); break;
            case 0x0B: r = Expand(v & 0xF, 4), g = Expand((v >> 4) & 0xF, 4), b = Expand((v >> 8) & 0xF, 4),
                       a = Expand(v >> 12, 4); break;
            case 0x0C: r = Expand(v >> 11, 5), g = Expand((v >> 6) & 0x1F, 5), b = Expand((v >> 1) & 0x1F, 5),
                       a = Expand(v & 1, 1); break;
            }
        }
        out[0] = uint8_t(r), out[1] = uint8_t(g), out[2] = uint8_t(b), out[3] = uint8_t(a);
    }
}

constexpr DkImageSwizzle kSwizzle[8] = {DkImageSwizzle_Red,  DkImageSwizzle_Green, DkImageSwizzle_Blue,
                                        DkImageSwizzle_Alpha, DkImageSwizzle_Zero, DkImageSwizzle_One,
                                        DkImageSwizzle_Zero, DkImageSwizzle_Zero};

bool IsDepthFormat(DkImageFormat f) {
    return f == DkImageFormat_Z16 || f == DkImageFormat_Z24X8 || f == DkImageFormat_ZF32 || f == DkImageFormat_Z24S8 ||
           f == DkImageFormat_ZF32_X24S8;
}

uint32_t LevelDim(uint32_t v, uint32_t level) { return std::max(1u, v >> level); }

} // namespace

bool DkRenderer::CreateTextureHeaps() {
    const uint32_t size = (kMaxImageDescriptors + kMaxSamplerDescriptors) * 32;
    descriptor_mem_ = MakeMemBlock(device_, size, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
    texture_size_ = kTexturePoolSize;
    texture_mem_ = MakeMemBlock(device_, texture_size_, DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image);
    return descriptor_mem_ && texture_mem_;
}

void DkRenderer::ResetTextures() {
    // Everything recorded so far may use these images: run it first.
    Flush();
    textures_.clear();
    image_descriptors_.clear();
    sampler_descriptors_.clear();
    texture_used_ = 0;
    next_image_descriptor_ = kNumPlaceholders;
    next_sampler_descriptor_ = 2;
    SNX_INFO("gfx", "texture pool / descriptor heap full: textures dropped");
}

void DkRenderer::InvalidateTextures(uint32_t addr, uint32_t size) {
    const uint64_t end = uint64_t(addr) + size;
    for (auto& [key, tex] : textures_) {
        const latte::TextureInfo& i = tex->info;
        const uint64_t l0 = latte::GetTextureLevel(i, 0).Size();
        const bool base_hit = i.addr < end && addr < uint64_t(i.addr) + 2 * l0;
        const bool mip_hit = i.mip_levels > 1 && i.mip_addr < end && addr < uint64_t(i.mip_addr) + l0;
        if (base_hit || mip_hit) tex->dirty = true;
    }
}

DkRenderer::Surface* DkRenderer::FindRenderTarget(const latte::TextureInfo& info) {
    if (info.dim != 1 && info.dim != 6) return nullptr;   // render targets are single 2D images
    for (auto it = surfaces_.lower_bound(SurfaceKey{info.addr, 0, 0, 0});
         it != surfaces_.end() && std::get<0>(it->first) == info.addr; ++it) {
        Surface* s = it->second.get();
        if (s->width >= info.width && s->height >= info.height) return s;
    }
    return nullptr;
}

uint32_t DkRenderer::ImageDescriptor(const DkImage* image, DkImageType type, const latte::TextureInfo& view,
                                     DkImageFormat format_override) {
    struct Key {
        const DkImage* image;
        uint32_t type, format, first_mip, num_mips, first_layer, num_layers;
        uint8_t sel[4];
    } key{image, uint32_t(type), uint32_t(format_override), view.first_mip, view.num_mips, view.first_layer,
          view.num_layers, {view.dst_sel[0], view.dst_sel[1], view.dst_sel[2], view.dst_sel[3]}};
    const uint64_t hash = Fnv(&key, sizeof(key));
    if (auto it = image_descriptors_.find(hash); it != image_descriptors_.end()) return it->second;
    if (next_image_descriptor_ >= kMaxImageDescriptors) return UINT32_MAX;

    DkImageView v;
    dkImageViewDefaults(&v, image);
    v.type = type;
    if (format_override != DkImageFormat_None) v.format = format_override;
    for (uint32_t c = 0; c < 4; ++c) v.swizzle[c] = kSwizzle[view.dst_sel[c] & 7];
    v.mipLevelOffset = uint8_t(view.first_mip);
    v.mipLevelCount = uint8_t(view.num_mips);
    if (type == DkImageType_2DArray || type == DkImageType_CubemapArray || type == DkImageType_1DArray) {
        v.layerOffset = uint16_t(view.first_layer);
        v.layerCount = uint16_t(view.num_layers);
    }
    const uint32_t id = next_image_descriptor_++;
    auto* heap = static_cast<DkImageDescriptor*>(dkMemBlockGetCpuAddr(descriptor_mem_));
    dkImageDescriptorInitialize(&heap[id], &v, false, false);
    descriptors_written_ = true;
    image_descriptors_.emplace(hash, id);
    return id;
}

uint32_t DkRenderer::ResolveSampler(const GpuState& st, bool vertex, const ShaderMeta::Texture& t) {
    if (t.sampler >= 18) return t.depth_compare ? 1 : 0;   // LATTE_DECOMPILER_SAMPLER_NONE
    const auto words = st.Sampler((vertex ? kSamplerVsBase : kSamplerPsBase) + t.sampler);
    const uint32_t key_words[4] = {words[0], words[1], words[2], t.depth_compare ? 1u : 0u};
    const uint64_t hash = Fnv(key_words, sizeof(key_words));
    if (auto it = sampler_descriptors_.find(hash); it != sampler_descriptors_.end()) return it->second;
    if (next_sampler_descriptor_ >= kMaxSamplerDescriptors) return t.depth_compare ? 1 : 0;

    // Cemu's Vulkan sampler setup (VulkanRendererCore.cpp), on deko3d.
    const uint32_t raw[3] = {words[0], words[1], words[2]};
    const latte::SamplerInfo s = latte::DecodeSampler(raw);
    DkSampler smp;
    dkSamplerDefaults(&smp);
    auto filter = [](uint8_t f) { return (f == 0 || f == 4) ? DkFilter_Nearest : DkFilter_Linear; };
    smp.minFilter = filter(s.min_filter);
    smp.magFilter = filter(s.mag_filter);
    if (s.mip_filter == 0) {
        smp.mipFilter = DkMipFilter_Nearest;
        smp.lodClampMin = 0.0f;
        smp.lodClampMax = 0.25f;
    } else {
        smp.mipFilter = s.mip_filter == 1 ? DkMipFilter_Nearest : DkMipFilter_Linear;
        smp.lodClampMin = s.min_lod;
        smp.lodClampMax = s.max_lod;
    }
    static constexpr DkWrapMode kWrap[8] = {DkWrapMode_Repeat,       DkWrapMode_MirroredRepeat,
                                            DkWrapMode_ClampToEdge,  DkWrapMode_MirrorClampToEdge,
                                            DkWrapMode_ClampToEdge,  DkWrapMode_ClampToBorder,
                                            DkWrapMode_ClampToBorder, DkWrapMode_ClampToBorder};
    for (uint32_t i = 0; i < 3; ++i) smp.wrapMode[i] = kWrap[s.clamp[i] & 7];
    smp.maxAnisotropy = s.max_aniso_log2 ? float(1u << s.max_aniso_log2) : 1.0f;
    smp.lodBias = s.lod_bias;
    if (t.depth_compare) {
        smp.compareEnable = true;
        smp.compareOp = DkCompareOp(s.depth_compare + 1);   // NEVER .. ALWAYS
    }
    const float border = s.border_type == 2 ? 1.0f : 0.0f;   // register colours: TODO
    for (uint32_t c = 0; c < 3; ++c) smp.borderColor[c].value_f = border;
    smp.borderColor[3].value_f = s.border_type == 0 ? 0.0f : 1.0f;

    const uint32_t id = next_sampler_descriptor_++;
    auto* heap = reinterpret_cast<DkSamplerDescriptor*>(static_cast<uint8_t*>(dkMemBlockGetCpuAddr(descriptor_mem_)) +
                                                        kMaxImageDescriptors * 32);
    dkSamplerDescriptorInitialize(&heap[id], &smp);
    descriptors_written_ = true;
    sampler_descriptors_.emplace(hash, id);
    return id;
}

DkRenderer::Texture* DkRenderer::GetTexture(const latte::TextureInfo& info) {
    struct Key {
        uint32_t addr, mip_addr, swizzle, width, height, depth, mip_levels, gx2_format, dim, tile_mode;
    } key{info.addr, info.mip_addr, info.swizzle, info.width, info.height, info.depth, info.mip_levels,
          info.gx2_format, info.dim, info.tile_mode};
    const uint64_t hash = Fnv(&key, sizeof(key));
    if (auto it = textures_.find(hash); it != textures_.end()) {
        Texture* tex = it->second.get();
        if (tex->dirty) {
            tex->dirty = false;
            const uint64_t l0 = latte::GetTextureLevel(info, 0).Size();
            if (uint64_t(info.addr) + l0 > os::Mem().CommittedEnd(info.addr)) return nullptr;
            const uint64_t h = HashGuest(os::Mem().Ptr<const uint8_t>(info.addr), l0);
            if (h != tex->data_hash && !UploadTexture(*tex)) return nullptr;
        }
        return tex;
    }

    if (info.dim == 6 || info.dim == 7) return nullptr;   // MSAA textures only exist as render targets
    auto tex = std::make_unique<Texture>();
    tex->info = info;
    tex->type = ImageTypeFor(info.dim);
    tex->expand = IsExpanded(info.gx2_format);
    tex->format = tex->expand ? DkImageFormat_RGBA8_Unorm : TranslateSurfaceFormat(info.gx2_format).dk;
    if (tex->format == DkImageFormat_None || IsDepthFormat(tex->format)) {
        static std::unordered_map<uint32_t, bool> warned;
        if (!warned[info.gx2_format]) {
            warned[info.gx2_format] = true;
            SNX_WARN("gfx", "texture format 0x%03x not supported yet", info.gx2_format);
        }
        return nullptr;
    }

    DkImageLayoutMaker lm;
    dkImageLayoutMakerDefaults(&lm, device_);
    lm.type = tex->type;
    lm.format = tex->format;
    lm.mipLevels = info.mip_levels;
    lm.dimensions[0] = info.width;
    lm.dimensions[1] = info.height;
    lm.dimensions[2] = 1;
    switch (tex->type) {
    case DkImageType_1DArray: lm.dimensions[1] = info.depth; break;
    case DkImageType_2DArray: case DkImageType_3D: lm.dimensions[2] = info.depth; break;
    case DkImageType_CubemapArray: lm.dimensions[2] = std::max(1u, info.depth / 6); break;
    default: break;
    }
    DkImageLayout layout;
    dkImageLayoutInitialize(&layout, &lm);
    const uint32_t align = dkImageLayoutGetAlignment(&layout);
    const uint64_t size = dkImageLayoutGetSize(&layout);
    uint32_t offset = AlignUp(texture_used_, align);
    if (offset + size > texture_size_) {
        if (size > texture_size_ / 4) return nullptr;
        ResetTextures();
        ++texture_resets_;
        offset = 0;
    }
    dkImageInitialize(&tex->image, &layout, texture_mem_, offset);
    texture_used_ = offset + uint32_t(size);
    if (!UploadTexture(*tex)) return nullptr;
    Texture* raw = tex.get();
    textures_.emplace(hash, std::move(tex));
    ++stats_.textures;
    stats_.texture_mib = texture_used_ >> 20;
    return raw;
}

bool DkRenderer::UploadTexture(Texture& tex) {
    auto& mem = os::Mem();
    const latte::TextureInfo& info = tex.info;
    // Detiling reads stay inside the committed mapping of each level's address.
    const uint64_t base_end = mem.CommittedEnd(info.addr);
    const uint64_t mip_end = info.mip_addr ? mem.CommittedEnd(info.mip_addr) : 0;
    if (uint64_t(info.addr) + latte::GetTextureLevel(info, 0).Size() > base_end) return false;
    uint64_t total = 0;
    for (uint32_t l = 0; l < info.mip_levels; ++l) {
        const latte::TextureLevel lv = latte::GetTextureLevel(info, l);
        total += AlignUp(uint32_t(tex.expand ? lv.Size() * (lv.bytes_per_block == 1 ? 4 : 2) : lv.Size()), 256);
    }
    if (total > upload_size_ / 2) return false;
    if (upload_cursor_ + total > upload_size_ / 2) Flush();

    std::vector<uint8_t> scratch;
    for (uint32_t l = 0; l < info.mip_levels; ++l) {
        const latte::TextureLevel lv = latte::GetTextureLevel(info, l);
        const uint64_t raw_size = lv.Size();
        const uint64_t out_size = tex.expand ? uint64_t(lv.blocks_x) * lv.blocks_y * lv.layers * 4 : raw_size;
        const UploadAlloc dst = Upload(uint32_t(out_size), 256);
        if (tex.expand) {
            scratch.resize(raw_size);
            latte::DetileTextureLevel(info, l, mem.Base(), l ? mip_end : base_end, scratch.data());
            ExpandToRgba8(info.gx2_format, scratch.data(), static_cast<uint8_t*>(dst.cpu),
                          uint64_t(lv.blocks_x) * lv.blocks_y * lv.layers);
        } else {
            latte::DetileTextureLevel(info, l, mem.Base(), l ? mip_end : base_end, static_cast<uint8_t*>(dst.cpu));
        }
        DkImageView view;
        dkImageViewDefaults(&view, &tex.image);
        view.mipLevelOffset = uint8_t(l);
        const DkCopyBuf src{dst.gpu, 0, 0};
        // Layers (or 3D depth) go in z; 1D textures have height 1.
        const DkImageRect rect{0, 0, 0, LevelDim(info.width, l), LevelDim(info.height, l), lv.layers};
        dkCmdBufCopyBufferToImage(cmdbuf_, &src, &view, &rect, 0);
    }
    tex.data_hash = HashGuest(mem.Ptr<const uint8_t>(info.addr), latte::GetTextureLevel(info, 0).Size());
    texture_uploads_pending_ = true;
    ++stats_.texture_uploads;
    return true;
}

DkResHandle DkRenderer::ResolveTexture(const GpuState& st, bool vertex, const ShaderMeta::Texture& t) {
    const uint32_t sampler = ResolveSampler(st, vertex, t);
    auto placeholder = [&] {
        uint32_t image = kTex2D;
        switch (t.dim) {
        case 0: image = kTex1D; break;
        case 2: image = kTex3D; break;
        case 3: image = kTexCubeArray; break;
        case 5: case 7: image = t.depth_compare ? kTexDepth2DArray : kTex2DArray; break;
        default: image = t.depth_compare ? kTexDepth2D : kTex2D; break;
        }
        ++stats_.texture_failures;
        return dkMakeTextureHandle(image, sampler);
    };

    const auto words = st.Resource((vertex ? kResVsBase : kResPsBase) + t.unit);
    const uint32_t raw[7] = {words[0], words[1], words[2], words[3], words[4], words[5], words[6]};
    const latte::TextureInfo info = latte::DecodeTexture(raw);
    if (!info.valid) return placeholder();

    if (Describing()) {
        char buf[160];
        std::snprintf(buf, sizeof(buf), "[%s u%u %08x %ux%ux%u fmt %03x dim %u tile %u sw %03x mips %u view %u+%u layers %u+%u] ",
                      vertex ? "vs" : "ps", t.unit, info.addr, info.width, info.height, info.depth, info.gx2_format,
                      info.dim, info.tile_mode, info.swizzle, info.mip_levels, info.first_mip, info.num_mips,
                      info.first_layer, info.num_layers);
        debug_textures_ += buf;
    }
    uint32_t image_id = UINT32_MAX;
    if (Surface* rt = FindRenderTarget(info)) {
        if (Describing()) debug_textures_ += "(rt) ";
        latte::TextureInfo view = info;
        view.first_mip = 0;
        view.num_mips = 1;
        image_id = ImageDescriptor(&rt->image, DkImageType_2D, view, DkImageFormat_None);
        if (rt_written_) rt_read_pending_ = true;   // fragment barrier before sampling it
        ++stats_.rt_textures;
    } else if (Texture* tex = GetTexture(info)) {
        latte::TextureInfo view = info;
        if (tex->type == DkImageType_CubemapArray) {
            // GX2 leaves the view at 1 slice for cube maps; the sampler needs
            // whole cubes (a 1-layer cube view is an invalid descriptor).
            view.first_layer = 0;
            view.num_layers = std::max(6u, info.depth / 6 * 6);
        } else if (tex->type == DkImageType_3D || tex->type == DkImageType_1D || tex->type == DkImageType_2D) {
            view.first_layer = 0;
            view.num_layers = 1;
        }
        image_id = ImageDescriptor(&tex->image, tex->type, view, DkImageFormat_None);
    }
    if (image_id == UINT32_MAX) {
        if (next_image_descriptor_ >= kMaxImageDescriptors) {
            ResetTextures();
            ++texture_resets_;
        }
        return placeholder();
    }
    return dkMakeTextureHandle(image_id, sampler);
}

void DkRenderer::PrepareTextures(const GpuState& st, const ShaderMeta& m, TextureBindings& out) {
    const bool vertex = m.stage == ShaderStage::Vertex;
    out.count = 0;
    for (const auto& t : m.textures) {
        if (t.binding < 0 || t.binding >= int(DK_NUM_TEXTURE_BINDINGS)) continue;
        while (out.count <= uint32_t(t.binding)) out.handles[out.count++] = dkMakeTextureHandle(kTex2D, 0);
        out.handles[t.binding] = ResolveTexture(st, vertex, t);
    }
}

} // namespace splatnx::gfx
