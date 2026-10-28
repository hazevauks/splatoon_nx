// SPDX-License-Identifier: MIT
// Frame capture for debugging (L3 + R3 on the Switch): the next presented
// frame logs every draw / clear / copy with its shaders, targets and textures,
// and every colour render target it drew into is saved as a .tga in
// <root>/dump/, together with the TV and DRC scan images.
#include "gfx/deko/dk_renderer.h"

#include "common/log.h"

#include <switch.h>

#include <sys/stat.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace splatnx::gfx {

namespace {

constexpr uint32_t kDumpMax = 2048;   // largest dumped image side
constexpr uint32_t kMaxDumpedTargets = 48;

/// Colour formats the 2D engine converts to RGBA8 in a blit.
bool Blittable(DkImageFormat f) {
    switch (f) {
    case DkImageFormat_RGBA8_Unorm: case DkImageFormat_RGBA8_Unorm_sRGB: case DkImageFormat_RGB10A2_Unorm:
    case DkImageFormat_RG11B10_Float: case DkImageFormat_RGBA16_Float: case DkImageFormat_R8_Unorm:
    case DkImageFormat_RG8_Unorm: case DkImageFormat_R16_Float: case DkImageFormat_RG16_Float:
    case DkImageFormat_R32_Float: case DkImageFormat_RGB565_Unorm:
        return true;
    default:
        return false;
    }
}

bool WriteTga(const std::string& path, const uint8_t* rgba, uint32_t w, uint32_t h, uint32_t stride) {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    uint8_t header[18] = {};
    header[2] = 2;   // uncompressed true colour
    header[12] = uint8_t(w), header[13] = uint8_t(w >> 8);
    header[14] = uint8_t(h), header[15] = uint8_t(h >> 8);
    header[16] = 32;
    header[17] = 0x28;   // 8 alpha bits, top-left origin
    std::fwrite(header, 1, sizeof(header), f);
    std::vector<uint8_t> row(size_t(w) * 4);
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t* src = rgba + size_t(y) * stride;
        for (uint32_t x = 0; x < w; ++x) {
            row[x * 4 + 0] = src[x * 4 + 2];
            row[x * 4 + 1] = src[x * 4 + 1];
            row[x * 4 + 2] = src[x * 4 + 0];
            row[x * 4 + 3] = 255;   // most targets carry no meaningful alpha
        }
        std::fwrite(row.data(), 1, row.size(), f);
    }
    std::fclose(f);
    return true;
}

} // namespace

void DkRenderer::NoteDumpTarget(Surface* s) {
    if (!dump_active_ || !s) return;
    if (std::find(dump_surfaces_.begin(), dump_surfaces_.end(), s) == dump_surfaces_.end())
        dump_surfaces_.push_back(s);
}

void DkRenderer::DumpImage(const DkImage& image, DkImageFormat format, uint32_t w, uint32_t h, const char* name) {
    if (!Blittable(format)) {
        SNX_INFO("dump", "%s: format %d not dumped", name, int(format));
        return;
    }
    w = std::min(w, kDumpMax);
    h = std::min(h, kDumpMax);
    if (!dump_mem_) {
        DkMemBlockMaker maker;
        dkMemBlockMakerDefaults(&maker, device_, kDumpMax * kDumpMax * 4);
        // CPU-cached for fast reads (byte reads of uncached memory took seconds
        // per image); the CPU cache is invalidated after each GPU write.
        maker.flags = DkMemBlockFlags_CpuCached | DkMemBlockFlags_GpuUncached | DkMemBlockFlags_Image;
        dump_mem_ = dkMemBlockCreate(&maker);
        if (!dump_mem_) return;
    }
    DkImageLayoutMaker lm;
    dkImageLayoutMakerDefaults(&lm, device_);
    lm.flags = DkImageFlags_PitchLinear | DkImageFlags_Usage2DEngine;
    lm.format = DkImageFormat_RGBA8_Unorm;
    lm.dimensions[0] = w;
    lm.dimensions[1] = h;
    lm.pitchStride = (w * 4 + 31) & ~31u;
    DkImageLayout layout;
    dkImageLayoutInitialize(&layout, &lm);
    DkImage linear;
    dkImageInitialize(&linear, &layout, dump_mem_, 0);

    DkImageView src, dst;
    dkImageViewDefaults(&src, &image);
    dkImageViewDefaults(&dst, &linear);
    const DkImageRect rect{0, 0, 0, w, h, 1};
    dkCmdBufBarrier(cmdbuf_, DkBarrier_Full, DkInvalidateFlags_Image);
    dkCmdBufBlitImage(cmdbuf_, &src, &rect, &dst, &rect, 0, 0);
    Flush();   // submit and wait: the pixels are in dump_mem_ now
    void* pixels = dkMemBlockGetCpuAddr(dump_mem_);
    armDCacheFlush(pixels, size_t(lm.pitchStride) * h);   // drop stale CPU cache lines
    const std::string path = dump_dir_ + "/" + name + ".tga";
    if (WriteTga(path, static_cast<const uint8_t*>(pixels), w, h, lm.pitchStride))
        SNX_INFO("dump", "wrote %s (%ux%u)", path.c_str(), w, h);
}

void DkRenderer::DumpFrameBoundary() {
    if (dump_active_) {
        dump_active_ = false;
        SNX_INFO("dump", "frame %u captured: %zu colour targets", stats_.frames, dump_surfaces_.size());
        mkdir(dump_dir_.c_str(), 0777);
        char name[96];
        uint32_t n = 0;
        for (const auto& [key, surf] : surfaces_) {
            Surface* s = surf.get();
            if (std::find(dump_surfaces_.begin(), dump_surfaces_.end(), s) == dump_surfaces_.end()) continue;
            if (n++ >= kMaxDumpedTargets) break;
            std::snprintf(name, sizeof(name), "f%u_rt_%08x_%ux%u_fmt%d", stats_.frames, std::get<0>(key), s->width,
                          s->height, int(s->format));
            DumpImage(s->image, s->format, s->width, s->height, name);
        }
        std::snprintf(name, sizeof(name), "f%u_scan_tv", stats_.frames);
        DumpImage(tv_image_, DkImageFormat_RGBA8_Unorm, kTvWidth, kTvHeight, name);
        std::snprintf(name, sizeof(name), "f%u_scan_drc", stats_.frames);
        DumpImage(drc_image_, DkImageFormat_RGBA8_Unorm, kDrcWidth, kDrcHeight, name);
        dump_surfaces_.clear();
    }
    if (dump_requested_.exchange(false)) {
        dump_active_ = true;
        dump_surfaces_.clear();
        SNX_INFO("dump", "capturing frame %u", stats_.frames + 1);
    }
}

} // namespace splatnx::gfx
