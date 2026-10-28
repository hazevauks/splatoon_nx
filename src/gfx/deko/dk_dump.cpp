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
constexpr uint32_t kMaxDumpedTargets = 12;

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
    std::vector<uint8_t> out(18 + size_t(w) * h * 4);
    uint8_t* header = out.data();
    header[2] = 2;   // uncompressed true colour
    header[12] = uint8_t(w), header[13] = uint8_t(w >> 8);
    header[14] = uint8_t(h), header[15] = uint8_t(h >> 8);
    header[16] = 32;
    header[17] = 0x28;   // 8 alpha bits, top-left origin
    std::vector<uint8_t> row(stride);
    uint8_t* dst = out.data() + 18;
    for (uint32_t y = 0; y < h; ++y) {
        std::memcpy(row.data(), rgba + size_t(y) * stride, stride);   // one bulk read of uncached memory
        for (uint32_t x = 0; x < w; ++x, dst += 4) {
            dst[0] = row[x * 4 + 2];
            dst[1] = row[x * 4 + 1];
            dst[2] = row[x * 4 + 0];
            dst[3] = 255;   // most targets carry no meaningful alpha
        }
    }
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    const bool ok = std::fwrite(out.data(), 1, out.size(), f) == out.size();
    std::fclose(f);
    return ok;
}

} // namespace

void DkRenderer::NoteDumpTarget(Surface* s) {
    if (!dump_active_ || !s) return;
    if (std::find(dump_surfaces_.begin(), dump_surfaces_.end(), s) == dump_surfaces_.end())
        dump_surfaces_.push_back(s);
}

void DkRenderer::DumpFrameBoundary() {
    if (dump_active_) {
        dump_active_ = false;
        SNX_INFO("dump", "frame %u captured: %zu colour targets", stats_.frames, dump_surfaces_.size());
        // Blit every image (2D engine, converting to RGBA8) into its own region
        // of a linear read-back block, submit once, then write the files.
        constexpr uint32_t kReadbackSize = 64u << 20;
        if (!dump_mem_) {
            DkMemBlockMaker maker;
            dkMemBlockMakerDefaults(&maker, device_, kReadbackSize);
            maker.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image;
            dump_mem_ = dkMemBlockCreate(&maker);
        }
        struct Pending {
            std::string name;
            uint32_t w, h, stride, offset;
        };
        std::vector<Pending> pending;
        uint32_t used = 0;
        auto queue = [&](const DkImage& image, DkImageFormat format, uint32_t w, uint32_t h, const char* name) {
            if (!dump_mem_ || !Blittable(format)) {
                SNX_INFO("dump", "%s: format %d not dumped", name, int(format));
                return;
            }
            w = std::min(w, kDumpMax);
            h = std::min(h, kDumpMax);
            DkImageLayoutMaker lm;
            dkImageLayoutMakerDefaults(&lm, device_);
            lm.flags = DkImageFlags_PitchLinear | DkImageFlags_Usage2DEngine;
            lm.format = DkImageFormat_RGBA8_Unorm;
            lm.dimensions[0] = w;
            lm.dimensions[1] = h;
            lm.pitchStride = (w * 4 + 31) & ~31u;
            DkImageLayout layout;
            dkImageLayoutInitialize(&layout, &lm);
            const uint32_t align = std::max<uint32_t>(dkImageLayoutGetAlignment(&layout), 0x1000);
            const uint32_t offset = (used + align - 1) & ~(align - 1);
            const uint32_t size = uint32_t(dkImageLayoutGetSize(&layout));
            if (offset + size > kReadbackSize) return;
            used = offset + size;
            DkImage linear;
            dkImageInitialize(&linear, &layout, dump_mem_, offset);
            DkImageView src, dst;
            dkImageViewDefaults(&src, &image);
            dkImageViewDefaults(&dst, &linear);
            const DkImageRect rect{0, 0, 0, w, h, 1};
            dkCmdBufBlitImage(cmdbuf_, &src, &rect, &dst, &rect, 0, 0);
            pending.push_back({name, w, h, lm.pitchStride, offset});
        };

        char name[96];
        uint32_t n = 0;
        dkCmdBufBarrier(cmdbuf_, DkBarrier_Full, DkInvalidateFlags_Image);
        for (const auto& [key, surf] : surfaces_) {
            Surface* s = surf.get();
            if (std::find(dump_surfaces_.begin(), dump_surfaces_.end(), s) == dump_surfaces_.end()) continue;
            if (n++ >= kMaxDumpedTargets) break;
            std::snprintf(name, sizeof(name), "f%u_rt_%08x_%ux%u_fmt%d", stats_.frames, std::get<0>(key), s->width,
                          s->height, int(s->format));
            queue(s->image, s->format, s->width, s->height, name);
        }
        std::snprintf(name, sizeof(name), "f%u_scan_tv", stats_.frames);
        queue(tv_image_, DkImageFormat_RGBA8_Unorm, kTvWidth, kTvHeight, name);
        std::snprintf(name, sizeof(name), "f%u_scan_drc", stats_.frames);
        queue(drc_image_, DkImageFormat_RGBA8_Unorm, kDrcWidth, kDrcHeight, name);

        const uint64_t t0 = armGetSystemTick();
        Flush();   // one submit + wait for all the blits
        const uint64_t t1 = armGetSystemTick();
        SNX_INFO("dump", "%zu images read back in %.1f ms, queue %s", pending.size(),
                 double(armTicksToNs(t1 - t0)) / 1e6, dkQueueIsInErrorState(queue_) ? "IN ERROR STATE" : "ok");
        mkdir(dump_dir_.c_str(), 0777);
        const auto* base = static_cast<const uint8_t*>(dkMemBlockGetCpuAddr(dump_mem_));
        for (const Pending& p : pending) {
            const std::string path = dump_dir_ + "/" + p.name + ".tga";
            if (WriteTga(path, base + p.offset, p.w, p.h, p.stride)) SNX_INFO("dump", "wrote %s (%ux%u)", path.c_str(), p.w, p.h);
        }
        SNX_INFO("dump", "files written in %.1f ms", double(armTicksToNs(armGetSystemTick() - t1)) / 1e6);
        dump_surfaces_.clear();
    }
    if (dump_requested_.exchange(false)) {
        dump_active_ = true;
        dump_surfaces_.clear();
        SNX_INFO("dump", "capturing frame %u", stats_.frames + 1);
    }
}

} // namespace splatnx::gfx
