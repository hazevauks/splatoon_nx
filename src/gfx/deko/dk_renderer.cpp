// SPDX-License-Identifier: MIT
#include "gfx/deko/dk_renderer.h"

#include "common/bswap.h"
#include "common/log.h"
#include "gfx/gx2/gx2_formats.h"
#include "gfx/latte/shader_identity.h"
#include "os/memory/guest_memory.h"

#include <switch.h>

#include <algorithm>
#include <cstring>

namespace splatnx::gfx {

using namespace gx2;
using namespace gx2::pm4;

namespace {

constexpr uint32_t kSurfacePoolSize = 384u << 20;   // render targets
constexpr uint32_t kCmdMemSize = 16u << 20;          // 2 x 8 MiB
constexpr uint32_t kUploadSize = 128u << 20;         // 2 x 64 MiB
// Headroom FlushIfLow keeps for one draw (vertex buffers are re-uploaded whole).
constexpr uint32_t kCmdHeadroom = 512u << 10, kUploadHeadroom = 16u << 20;
constexpr uint32_t kShaderArenaSize = 64u << 20;   // all of Splatoon's translated shader code is ~47 MiB

uint32_t AlignUp(uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); }

DkMemBlock MakeMemBlock(DkDevice dev, uint32_t size, uint32_t flags) {
    DkMemBlockMaker maker;
    dkMemBlockMakerDefaults(&maker, dev, AlignUp(size, DK_MEMBLOCK_ALIGNMENT));
    maker.flags = flags;
    return dkMemBlockCreate(&maker);
}

// Latte (R7xx) -> Maxwell fixed-function enums.
constexpr DkBlendFactor kBlendFactor[21] = {
    DkBlendFactor_Zero,        DkBlendFactor_One,           DkBlendFactor_SrcColor,     DkBlendFactor_InvSrcColor,
    DkBlendFactor_SrcAlpha,    DkBlendFactor_InvSrcAlpha,   DkBlendFactor_DstAlpha,     DkBlendFactor_InvDstAlpha,
    DkBlendFactor_DstColor,    DkBlendFactor_InvDstColor,   DkBlendFactor_SrcAlphaSaturate,
    DkBlendFactor_SrcAlpha,    DkBlendFactor_InvSrcAlpha,   // BOTH_(INV_)SRC_ALPHA (legacy D3D9) approximated
    DkBlendFactor_ConstColor,  DkBlendFactor_InvConstColor, DkBlendFactor_Src1Color,    DkBlendFactor_InvSrc1Color,
    DkBlendFactor_Src1Alpha,   DkBlendFactor_InvSrc1Alpha,  DkBlendFactor_ConstAlpha,   DkBlendFactor_InvConstAlpha,
};
constexpr DkBlendOp kBlendOp[5] = {DkBlendOp_Add, DkBlendOp_Sub, DkBlendOp_Min, DkBlendOp_Max, DkBlendOp_RevSub};

DkCompareOp CompareOp(uint32_t latte) { return DkCompareOp(int(latte & 7) + 1); }   // NEVER=0 .. ALWAYS=7
DkStencilOp StencilOp(uint32_t latte) { return DkStencilOp(int(latte & 7) + 1); }

DkImageRect Rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h) { return DkImageRect{x, y, 0, w, h, 1}; }

uint32_t Pitch(const gx2::Surface& s) { return s.pitch ? uint32_t(s.pitch) : uint32_t(s.width); }

} // namespace

DkRenderer::~DkRenderer() { Shutdown(); }

// ---------------------------------------------------------------------------
// Init / shutdown
// ---------------------------------------------------------------------------
bool DkRenderer::Init(const std::string& shader_cache_path, const std::string& harvest_path) {
    {
        dump_dir_ = harvest_path.substr(0, harvest_path.rfind('/')) + "/dump";
        const std::string flag = harvest_path.substr(0, harvest_path.rfind('/')) + "/gpu_debug";
        if (std::FILE* f = std::fopen(flag.c_str(), "rb")) {
            std::fclose(f);
            debug_sync_ = true;
            SNX_WARN("gfx", "GPU debug: every draw is submitted and waited for (%s present)", flag.c_str());
        }
    }
    DkDeviceMaker dev_maker;
    dkDeviceMakerDefaults(&dev_maker);
    // Cemu's Vulkan conventions, which the translated shaders follow: depth
    // range [0,1] (the shaders remap GL clip z themselves) and window y
    // growing downwards, so images keep the Wii U's row order (row 0 = top).
    dev_maker.flags = DkDeviceFlags_DepthZeroToOne | DkDeviceFlags_OriginUpperLeft;
    device_ = dkDeviceCreate(&dev_maker);
    if (!device_) return false;

    // Swapchain + scan images share one image memblock.
    DkImageLayoutMaker lm;
    dkImageLayoutMakerDefaults(&lm, device_);
    lm.flags = DkImageFlags_UsageRender | DkImageFlags_UsagePresent | DkImageFlags_Usage2DEngine | DkImageFlags_HwCompression;
    lm.format = DkImageFormat_RGBA8_Unorm;
    lm.dimensions[0] = kFbWidth;
    lm.dimensions[1] = kFbHeight;
    DkImageLayout fb_layout;
    dkImageLayoutInitialize(&fb_layout, &lm);
    const uint32_t fb_size = AlignUp(uint32_t(dkImageLayoutGetSize(&fb_layout)), dkImageLayoutGetAlignment(&fb_layout));

    lm.flags = DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine;
    lm.dimensions[0] = kDrcWidth;
    lm.dimensions[1] = kDrcHeight;
    DkImageLayout drc_layout;
    dkImageLayoutInitialize(&drc_layout, &lm);
    const uint32_t drc_size = AlignUp(uint32_t(dkImageLayoutGetSize(&drc_layout)), dkImageLayoutGetAlignment(&drc_layout));

    fb_mem_ = MakeMemBlock(device_, fb_size * 3 + drc_size,
                           DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image);
    const DkImage* swap_images[2];
    for (uint32_t i = 0; i < 2; ++i) {
        dkImageInitialize(&framebuffers_[i], &fb_layout, fb_mem_, i * fb_size);
        swap_images[i] = &framebuffers_[i];
    }
    dkImageInitialize(&tv_image_, &fb_layout, fb_mem_, 2 * fb_size);
    dkImageInitialize(&drc_image_, &drc_layout, fb_mem_, 3 * fb_size);

    DkSwapchainMaker sc_maker;
    dkSwapchainMakerDefaults(&sc_maker, device_, nwindowGetDefault(), swap_images, 2);
    swapchain_ = dkSwapchainCreate(&sc_maker);

    surface_size_ = kSurfacePoolSize;
    surface_mem_ = MakeMemBlock(device_, surface_size_, DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image);
    cmd_size_ = kCmdMemSize;
    cmd_mem_ = MakeMemBlock(device_, cmd_size_, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
    upload_size_ = kUploadSize;
    upload_mem_ = MakeMemBlock(device_, upload_size_, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);

    DkQueueMaker q_maker;
    dkQueueMakerDefaults(&q_maker, device_);
    q_maker.flags = DkQueueFlags_Graphics;
    queue_ = dkQueueCreate(&q_maker);

    DkCmdBufMaker cb_maker;
    dkCmdBufMakerDefaults(&cb_maker, device_);
    cb_maker.userData = this;
    cb_maker.cbAddMem = &DkRenderer::CmdBufAddMem;
    cmdbuf_ = dkCmdBufCreate(&cb_maker);

    shaders_ = std::make_unique<ShaderCache>(device_, kShaderArenaSize);
    shaders_->Load(shader_cache_path);
    shaders_->SetHarvestDir(harvest_path);
    if (!CreateTextureHeaps() || !CreatePlaceholderTextures()) SNX_ERROR("gfx", "texture heaps failed");

    SNX_INFO("gfx", "deko3d ready: fb %ux%u, surface pool %u MiB", kFbWidth, kFbHeight, kSurfacePoolSize >> 20);
    return device_ && queue_ && swapchain_ && cmdbuf_ && surface_mem_;
}

void DkRenderer::Shutdown() {
    if (!device_) return;
    dkQueueWaitIdle(queue_);
    surfaces_.clear();
    shaders_.reset();
    if (swapchain_) dkSwapchainDestroy(swapchain_);
    if (cmdbuf_) dkCmdBufDestroy(cmdbuf_);
    if (queue_) dkQueueDestroy(queue_);
    textures_.clear();
    for (DkMemBlock m : {dump_mem_, texture_mem_, descriptor_mem_, upload_mem_, cmd_mem_, surface_mem_, fb_mem_})
        if (m) dkMemBlockDestroy(m);
    dkDeviceDestroy(device_);
    device_ = nullptr;
}

// ---------------------------------------------------------------------------
// Frame / memory management
// ---------------------------------------------------------------------------
void DkRenderer::CmdBufAddMem(void* userdata, DkCmdBuf cmdbuf, size_t min_req_size) {
    auto* self = static_cast<DkRenderer*>(userdata);
    const uint32_t half = self->cmd_size_ / 2;
    const uint32_t chunk = AlignUp(std::max<uint32_t>(kCmdChunk, uint32_t(min_req_size)), DK_CMDMEM_ALIGNMENT);
    if (self->cmd_cursor_ + chunk > half) {
        // FlushIfLow keeps headroom before every draw, so this is one draw
        // recording more than kCmdHeadroom. Reusing memory the GPU has not
        // consumed would corrupt commands: stop instead.
        SNX_ERROR("gfx", "command memory exhausted (%u bytes requested)", uint32_t(min_req_size));
        diagAbortWithResult(MAKERESULT(Module_Libnx, LibnxError_OutOfMemory));
    }
    dkCmdBufAddMemory(cmdbuf, self->cmd_mem_, self->frame_slot_ * half + self->cmd_cursor_, chunk);
    self->cmd_cursor_ += chunk;
}

void DkRenderer::BeginFrameIfNeeded() {
    if (in_frame_) return;
    // Wait for the GPU to finish the frame that last used this slot.
    if (fence_pending_[frame_slot_]) dkFenceWait(&fences_[frame_slot_], -1);
    cmd_cursor_ = 0;
    upload_cursor_ = 0;
    guest_uploads_.clear();
    dkCmdBufClear(cmdbuf_);
    CmdBufAddMem(this, cmdbuf_, kCmdChunk);
    BindDescriptorSets();
    in_frame_ = true;
    targets_dirty_ = true;
}

void DkRenderer::BindDescriptorSets() {
    if (!descriptor_mem_) return;
    const DkGpuAddr set = dkMemBlockGetGpuAddr(descriptor_mem_);
    dkCmdBufBindImageDescriptorSet(cmdbuf_, set, kMaxImageDescriptors);
    dkCmdBufBindSamplerDescriptorSet(cmdbuf_, set + kMaxImageDescriptors * sizeof(DkImageDescriptor),
                                     kMaxSamplerDescriptors);
}

void DkRenderer::DebugSync() {
    if (!debug_sync_ || gpu_failed_) return;
    DkFence fence{};
    dkCmdBufSignalFence(cmdbuf_, &fence, true);
    dkQueueSubmitCommands(queue_, dkCmdBufFinishList(cmdbuf_));
    dkQueueFlush(queue_);
    const DkResult r = dkFenceWait(&fence, 2000000000ll);   // 2 s
    dkCmdBufClear(cmdbuf_);
    cmd_cursor_ = 0;
    upload_cursor_ = 0;
    guest_uploads_.clear();
    CmdBufAddMem(this, cmdbuf_, kCmdChunk);
    BindDescriptorSets();
    if (r != DkResult_Success || dkQueueIsInErrorState(queue_)) {
        // A fault is only reported by the submission after the faulting one.
        gpu_failed_ = true;
        SNX_ERROR("gfx", "GPU %s after: %s", r == DkResult_Timeout ? "TIMEOUT" : "ERROR", debug_op_.c_str());
        SNX_ERROR("gfx", "previous operation: %s", debug_prev_op_.c_str());
    }
    debug_prev_op_ = debug_op_;
}

void DkRenderer::FullBarrier(uint32_t invalidate) {
    dkCmdBufBarrier(cmdbuf_, DkBarrier_Full, invalidate);
    ++full_barriers_since_kick_;
}

void DkRenderer::KickIfManyBarriers() {
    if (full_barriers_since_kick_ < 256) return;
    // Submit and flush without waiting: the command memory keeps growing in
    // this frame's half, the GPFIFO entries reach the GPU now.
    dkQueueSubmitCommands(queue_, dkCmdBufFinishList(cmdbuf_));
    dkQueueFlush(queue_);
    BindDescriptorSets();
    full_barriers_since_kick_ = 0;
}

void DkRenderer::FlushIfLow() {
    if (cmd_cursor_ + kCmdHeadroom <= cmd_size_ / 2 && upload_cursor_ + kUploadHeadroom <= upload_size_ / 2) return;
    Flush();
}

void DkRenderer::Flush() {
    // Run what is recorded, then reuse this frame's memory. Draws re-bind all
    // their state, so nothing has to be replayed.
    dkQueueSubmitCommands(queue_, dkCmdBufFinishList(cmdbuf_));
    dkQueueWaitIdle(queue_);
    full_barriers_since_kick_ = 0;
    dkCmdBufClear(cmdbuf_);
    cmd_cursor_ = 0;
    upload_cursor_ = 0;
    guest_uploads_.clear();
    CmdBufAddMem(this, cmdbuf_, kCmdChunk);
    BindDescriptorSets();
    ++stats_.flushes;
}

DkGpuAddr DkRenderer::UploadGuest(uint32_t addr, uint32_t size, uint32_t alloc_size, uint32_t align) {
    // Guest data the GPU reads in this frame cannot change before the frame
    // ends (the game would race its own GPU), so one copy per range is enough.
    const uint64_t key = (uint64_t(addr) << 32) | size;
    if (auto it = guest_uploads_.find(key); it != guest_uploads_.end() && (it->second & (align - 1)) == 0)
        return it->second;
    const UploadAlloc a = Upload(alloc_size, std::max<uint32_t>(align, 16));
    std::memcpy(a.cpu, os::Mem().Ptr<const uint8_t>(addr), size);
    guest_uploads_[key] = a.gpu;
    return a.gpu;
}

DkRenderer::UploadAlloc DkRenderer::Upload(uint32_t size, uint32_t align) {
    const uint32_t half = upload_size_ / 2;
    uint32_t off = AlignUp(upload_cursor_, align);
    if (off + size > half) {
        SNX_ERROR("gfx", "upload ring exhausted (%u bytes requested)", size);
        off = 0;   // corrupts in-flight data, but keeps running; see GPU roadmap
    }
    upload_cursor_ = off + size;
    const uint32_t abs = frame_slot_ * half + off;
    return {static_cast<uint8_t*>(dkMemBlockGetCpuAddr(upload_mem_)) + abs, dkMemBlockGetGpuAddr(upload_mem_) + abs};
}

bool DkRenderer::CreateImage(DkImage& out, uint32_t w, uint32_t h, DkImageFormat fmt, uint32_t flags, DkImageType type,
                             uint32_t depth) {
    DkImageLayoutMaker lm;
    dkImageLayoutMakerDefaults(&lm, device_);
    lm.type = type;
    lm.flags = flags;
    lm.format = fmt;
    lm.dimensions[0] = w;
    lm.dimensions[1] = h;
    lm.dimensions[2] = depth;
    DkImageLayout layout;
    dkImageLayoutInitialize(&layout, &lm);
    const uint32_t offset = AlignUp(surface_used_, dkImageLayoutGetAlignment(&layout));
    const uint32_t size = uint32_t(dkImageLayoutGetSize(&layout));
    if (offset + size > surface_size_) {
        SNX_ERROR("gfx", "surface pool exhausted (%ux%u)", w, h);
        return false;
    }
    dkImageInitialize(&out, &layout, surface_mem_, offset);
    surface_used_ = offset + size;
    return true;
}

static DkImageFormat DepthImageFormat(uint32_t gx2_format) {
    switch (gx2_format) {
    case 0x005: return DkImageFormat_Z16;
    case 0x80E: return DkImageFormat_ZF32;
    case 0x811: case 0x81C: return DkImageFormat_ZF32_X24S8;
    default: return DkImageFormat_Z24S8;
    }
}

DkRenderer::Surface* DkRenderer::GetSurface(uint32_t guest_addr, uint32_t pitch, uint32_t height, uint32_t gx2_format,
                                            bool depth, bool create) {
    // One shape per guest surface whichever path asks for it: GX2 structs
    // (clears, scan copies) and the CB/DB registers (draws) agree on the
    // pitch, and on the height once rounded to the 8-row tile.
    const uint32_t width = std::max<uint32_t>(pitch, 8);
    height = AlignUp(std::max<uint32_t>(height, 1), 8);
    SurfaceFormatInfo fi = TranslateSurfaceFormat(gx2_format);
    if (depth) fi.dk = DepthImageFormat(gx2_format);
    if (fi.dk == DkImageFormat_None) {
        static std::unordered_map<uint32_t, bool> warned;
        if (!warned[gx2_format]) {
            warned[gx2_format] = true;
            SNX_WARN("gfx", "unsupported surface format 0x%03x", gx2_format);
        }
        return nullptr;
    }
    const SurfaceKey key{guest_addr, width, height, uint32_t(fi.dk)};
    if (auto it = surfaces_.find(key); it != surfaces_.end()) return it->second.get();
    if (!create) return nullptr;
    auto s = std::make_unique<Surface>();
    const uint32_t flags = DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine | DkImageFlags_HwCompression;
    if (!CreateImage(s->image, width, height, fi.dk, flags)) return nullptr;
    s->format = fi.dk;
    s->width = width;
    s->height = height;
    Surface* raw = s.get();
    surfaces_[key] = std::move(s);
    if (surfaces_.size() % 32 == 0)
        SNX_INFO("gfx", "%zu render target shapes, %u MiB used", surfaces_.size(), surface_used_ >> 20);
    return raw;
}

// ---------------------------------------------------------------------------
// GpuBackend
// ---------------------------------------------------------------------------
void DkRenderer::ClearColor(const ColorBuffer& cb, const float rgba[4]) {
    BeginFrameIfNeeded();
    const auto& s = cb.surface;
    Surface* surf = GetSurface(s.image, Pitch(s), s.height, s.format, false);
    if (!surf) return;
    DkImageView view;
    dkImageViewDefaults(&view, &surf->image);
    dkCmdBufBindRenderTarget(cmdbuf_, &view, nullptr);
    const DkScissor full{0, 0, surf->width, surf->height};
    dkCmdBufSetScissors(cmdbuf_, 0, &full, 1);
    dkCmdBufClearColorFloat(cmdbuf_, 0, DkColorMask_RGBA, rgba[0], rgba[1], rgba[2], rgba[3]);
    targets_dirty_ = true;
    rt_written_ = true;
    ++stats_.clears;
    NoteDumpTarget(surf);
    if (Describing()) {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "clear color %08x %ux%u fmt %d to %.3f %.3f %.3f %.3f", uint32_t(s.image),
                      surf->width, surf->height, int(surf->format), rgba[0], rgba[1], rgba[2], rgba[3]);
        debug_op_ = buf;
        if (dump_active_) SNX_INFO("dump", "%s", buf);
        DebugSync();
    }
}

void DkRenderer::ClearDepthStencil(const DepthBuffer& db, uint32_t flags, float depth, uint8_t stencil) {
    BeginFrameIfNeeded();
    const auto& s = db.surface;
    Surface* surf = GetSurface(s.image, Pitch(s), s.height, s.format, true);
    if (!surf) return;
    DkImageView view;
    dkImageViewDefaults(&view, &surf->image);
    dkCmdBufBindRenderTargets(cmdbuf_, nullptr, 0, &view);
    const DkScissor full{0, 0, surf->width, surf->height};
    dkCmdBufSetScissors(cmdbuf_, 0, &full, 1);
    dkCmdBufClearDepthStencil(cmdbuf_, flags & kClearDepth, depth, (flags & kClearStencil) ? 0xFF : 0, stencil);
    targets_dirty_ = true;
    rt_written_ = true;
    ++stats_.clears;
}

void DkRenderer::CopyToScanBuffer(const ColorBuffer& cb, ScanTarget target) {
    BeginFrameIfNeeded();
    const auto& s = cb.surface;
    Surface* surf = GetSurface(s.image, Pitch(s), s.height, s.format, false);
    if (!surf) return;
    const bool tv = target == ScanTarget::TV;
    DkImageView src, dst;
    dkImageViewDefaults(&src, &surf->image);
    dkImageViewDefaults(&dst, tv ? &tv_image_ : &drc_image_);
    // Visible part only: the image is pitch wide and tile-aligned in height.
    const DkImageRect src_rect = Rect(0, 0, std::min<uint32_t>(s.width, surf->width), std::min<uint32_t>(s.height, surf->height));
    const DkImageRect dst_rect = tv ? Rect(0, 0, kTvWidth, kTvHeight) : Rect(0, 0, kDrcWidth, kDrcHeight);
    // Same row order as scan-out (upper-left origin device).
    dkCmdBufBlitImage(cmdbuf_, &src, &src_rect, &dst, &dst_rect, DkBlitFlag_FilterLinear, 0);
    ++stats_.scan_copies;
}

void DkRenderer::CopySurface(const gx2::Surface& src, uint32_t src_mip, uint32_t src_slice, const gx2::Surface& dst,
                             uint32_t dst_mip, uint32_t dst_slice) {
    // GPU-side copies between surfaces the game rendered (render targets):
    // the destination becomes a render-target image too, so sampling it finds
    // the copied pixels. Sources that were never rendered live in guest
    // memory and are picked up by the texture path instead.
    BeginFrameIfNeeded();
    static uint32_t skipped = 0;
    const bool depth = uint32_t(src.use) & 4;   // GX2_SURFACE_USE_DEPTH_BUFFER
    if (src_mip || src_slice || dst_mip || dst_slice) {
        if (skipped++ < 16) SNX_WARN("gfx", "GX2CopySurface mip/slice %u/%u -> %u/%u not supported", src_mip, src_slice, dst_mip, dst_slice);
        return;
    }
    Surface* s = GetSurface(src.image, Pitch(src), src.height, src.format, depth, false);
    if (!s) return;
    Surface* d = GetSurface(dst.image, Pitch(dst), dst.height, dst.format, depth);
    if (!d || d == s) return;
    DkImageView sv, dv;
    dkImageViewDefaults(&sv, &s->image);
    dkImageViewDefaults(&dv, &d->image);
    const DkImageRect sr = Rect(0, 0, std::min<uint32_t>(src.width, s->width), std::min<uint32_t>(src.height, s->height));
    const DkImageRect dr = Rect(0, 0, std::min<uint32_t>(dst.width, d->width), std::min<uint32_t>(dst.height, d->height));
    FullBarrier(DkInvalidateFlags_Image);
    if (s->format == d->format && sr.width == dr.width && sr.height == dr.height)
        dkCmdBufCopyImage(cmdbuf_, &sv, &sr, &dv, &dr, 0);
    else if (!depth)
        dkCmdBufBlitImage(cmdbuf_, &sv, &sr, &dv, &dr, DkBlitFlag_FilterLinear, 0);
    rt_written_ = true;
    targets_dirty_ = true;
    if (!depth) NoteDumpTarget(d);
    if (Describing()) {
        char buf[160];
        std::snprintf(buf, sizeof(buf), "copy surface %08x %ux%u fmt %d -> %08x %ux%u fmt %d", uint32_t(src.image),
                      s->width, s->height, int(s->format), uint32_t(dst.image), d->width, d->height, int(d->format));
        debug_op_ = buf;
        if (dump_active_) SNX_INFO("dump", "%s", buf);
        DebugSync();
    }
}

void DkRenderer::FillScanBuffer(ScanTarget target, float r, float g, float b) {
    BeginFrameIfNeeded();
    DkImageView view;
    dkImageViewDefaults(&view, target == ScanTarget::TV ? &tv_image_ : &drc_image_);
    dkCmdBufBindRenderTarget(cmdbuf_, &view, nullptr);
    const DkScissor full{0, 0, target == ScanTarget::TV ? kTvWidth : kDrcWidth,
                         target == ScanTarget::TV ? kTvHeight : kDrcHeight};
    dkCmdBufSetScissors(cmdbuf_, 0, &full, 1);
    dkCmdBufClearColorFloat(cmdbuf_, 0, DkColorMask_RGBA, r, g, b, 1.0f);
    targets_dirty_ = true;
}

void DkRenderer::SwapScanBuffers() {
    BeginFrameIfNeeded();
    DumpFrameBoundary();
    if (stats_.frames % 300 == 0 && stats_.draws) {
        size_t hits = 0;
        for (const auto& [key, found] : seen_shaders_) hits += found;
        SNX_INFO("shader", "frame %u: %zu/%zu distinct shaders in cache; draws %u received, %u dropped, %u resolved, %u issued, %u VS / %u PS misses, %u flushes",
                 stats_.frames, hits, seen_shaders_.size(), stats_.draws, stats_.draws_skipped, stats_.draws_resolved,
                 stats_.draws_issued, stats_.vs_misses,
                 stats_.ps_misses, stats_.flushes);
        SNX_INFO("gfx", "textures: %u cached (%u MiB), %u uploads, %u render target reads, %u placeholders",
                 stats_.textures, stats_.texture_mib, stats_.texture_uploads, stats_.rt_textures,
                 stats_.texture_failures);
    }
    const CompositeLayout layout = layout_provider_ ? layout_provider_() : CompositeLayout{};
    const int slot = dkQueueAcquireImage(queue_, swapchain_);

    DkImageView fb;
    dkImageViewDefaults(&fb, &framebuffers_[slot]);
    dkCmdBufBindRenderTarget(cmdbuf_, &fb, nullptr);
    const DkScissor full{0, 0, kFbWidth, kFbHeight};
    dkCmdBufSetScissors(cmdbuf_, 0, &full, 1);
    dkCmdBufClearColorFloat(cmdbuf_, 0, DkColorMask_RGBA, 0.0f, 0.0f, 0.0f, 1.0f);
    dkCmdBufBarrier(cmdbuf_, DkBarrier_Fragments, 0);

    DkImageView tv, drc;
    dkImageViewDefaults(&tv, &tv_image_);
    dkImageViewDefaults(&drc, &drc_image_);
    const DkImageRect tv_src = Rect(0, 0, kTvWidth, kTvHeight), drc_src = Rect(0, 0, kDrcWidth, kDrcHeight);
    auto blit = [&](const DkImageView& src, const DkImageRect& src_rect, const CompositeLayout::Rect& r) {
        if (!r.w || !r.h) return;
        const DkImageRect dst = Rect(r.x, r.y, r.w, r.h);
        dkCmdBufBlitImage(cmdbuf_, &src, &src_rect, &fb, &dst, DkBlitFlag_FilterLinear, 0);
    };
    if (layout.drc_on_top) {
        if (layout.tv_visible) blit(tv, tv_src, layout.tv);
        if (layout.drc_visible) blit(drc, drc_src, layout.drc);
    } else {
        if (layout.drc_visible) blit(drc, drc_src, layout.drc);
        if (layout.tv_visible) blit(tv, tv_src, layout.tv);
    }

    if (layout.cursor_visible) {
        // A cursor without a shader: two scissored clears (white outline,
        // dark centre).
        dkCmdBufBarrier(cmdbuf_, DkBarrier_Fragments, 0);
        auto box = [&](uint32_t half, float c) {
            const uint32_t x = layout.cursor_x > half ? layout.cursor_x - half : 0;
            const uint32_t y = layout.cursor_y > half ? layout.cursor_y - half : 0;
            const DkScissor sc{x, y, 2 * half, 2 * half};
            dkCmdBufSetScissors(cmdbuf_, 0, &sc, 1);
            dkCmdBufClearColorFloat(cmdbuf_, 0, DkColorMask_RGBA, c, c, c, 1.0f);
        };
        box(10, 1.0f);
        box(6, 0.1f);
    }

    dkCmdBufBarrier(cmdbuf_, DkBarrier_Fragments, 0);
    dkCmdBufSignalFence(cmdbuf_, &fences_[frame_slot_], true);
    fence_pending_[frame_slot_] = true;
    dkQueueSubmitCommands(queue_, dkCmdBufFinishList(cmdbuf_));
    dkQueuePresentImage(queue_, swapchain_, slot);
    full_barriers_since_kick_ = 0;

    frame_slot_ ^= 1;
    in_frame_ = false;
    ++stats_.frames;
}

void DkRenderer::Invalidate(uint32_t mode, uint32_t addr, uint32_t size) {
    // GX2Invalidate is the signal that CPU-written data changed. Vertex and
    // uniform data is re-uploaded per draw anyway (TODO: cache those too).
    if (mode & kInvalidateTexture) InvalidateTextures(addr, size);
}

// ---------------------------------------------------------------------------
// Draw path
// ---------------------------------------------------------------------------
void DkRenderer::BindTargets(const GpuState& state) {
    DkImageView color_views[8];
    const DkImageView* color_ptrs[8];
    uint32_t num_color = 0;
    for (uint32_t i = 0; i < 8; ++i) {
        const ColorTarget t = state.DecodeColorTarget(i);
        if (!t.enabled) break;   // GX2 targets are contiguous from 0 in practice
        Surface* s = GetSurface(t.base, t.pitch, t.height, t.format, false);
        if (!s) break;
        NoteDumpTarget(s);
        dkImageViewDefaults(&color_views[num_color], &s->image);
        color_ptrs[num_color] = &color_views[num_color];
        ++num_color;
    }
    DkImageView depth_view;
    const DkImageView* depth_ptr = nullptr;
    const DepthTarget d = state.DecodeDepthTarget();
    if (d.enabled) {
        if (Surface* s = GetSurface(d.base, d.pitch, d.height, d.format, true)) {
            dkImageViewDefaults(&depth_view, &s->image);
            depth_ptr = &depth_view;
        }
    }
    dkCmdBufBindRenderTargets(cmdbuf_, color_ptrs, num_color, depth_ptr);
}

void DkRenderer::ApplyFixedFunction(const GpuState& st) {
    // Viewport & scissor
    const Viewport v = st.DecodeViewport();
    const DkViewport vp{v.x, v.y, v.width, v.height, v.near_z, v.far_z};
    dkCmdBufSetViewports(cmdbuf_, 0, &vp, 1);
    const auto sc = st.DecodeScissor();
    const DkScissor scissor{sc[0], sc[1], sc[2] > sc[0] ? sc[2] - sc[0] : 0, sc[3] > sc[1] ? sc[3] - sc[1] : 0};
    dkCmdBufSetScissors(cmdbuf_, 0, &scissor, 1);

    // Rasterizer (PA_SU_SC_MODE_CNTL)
    const uint32_t mode = st.Reg(reg::PA_SU_SC_MODE_CNTL);
    DkRasterizerState rs;
    dkRasterizerStateDefaults(&rs);
    const bool cull_front = mode & 1, cull_back = mode & 2;
    rs.cullMode = cull_front && cull_back ? DkFace_FrontAndBack : cull_front ? DkFace_Front : cull_back ? DkFace_Back : DkFace_None;
    rs.frontFace = (mode & 4) ? DkFrontFace_CW : DkFrontFace_CCW;
    rs.rasterizerEnable = !((st.Reg(reg::PA_CL_CLIP_CNTL) >> 22) & 1);   // DX_RASTERIZATION_KILL
    // POLY_OFFSET_FRONT_ENABLE: Cemu uses the front values for all faces.
    const bool poly_offset = (mode >> 11) & 1;
    rs.depthBiasEnableMask = poly_offset ? 7 : 0;
    dkCmdBufBindRasterizerState(cmdbuf_, &rs);
    if (poly_offset)
        dkCmdBufSetDepthBias(cmdbuf_, st.RegF(reg::PA_SU_POLY_OFFSET_FRONT_SCALE + 1),
                             st.RegF(reg::PA_SU_POLY_OFFSET_CLAMP),
                             st.RegF(reg::PA_SU_POLY_OFFSET_FRONT_SCALE) / 16.0f);

    // Depth / stencil (DB_DEPTH_CONTROL)
    const uint32_t dc = st.Reg(reg::DB_DEPTH_CONTROL);
    DkDepthStencilState ds;
    dkDepthStencilStateDefaults(&ds);
    ds.stencilTestEnable = dc & 1;
    ds.depthTestEnable = (dc >> 1) & 1;
    ds.depthWriteEnable = (dc >> 2) & 1;
    ds.depthCompareOp = CompareOp(dc >> 4);
    ds.stencilFrontCompareOp = CompareOp(dc >> 8);
    ds.stencilFrontFailOp = StencilOp(dc >> 11);
    ds.stencilFrontPassOp = StencilOp(dc >> 14);
    ds.stencilFrontDepthFailOp = StencilOp(dc >> 17);
    const bool backface = (dc >> 7) & 1;
    ds.stencilBackCompareOp = backface ? CompareOp(dc >> 20) : ds.stencilFrontCompareOp;
    ds.stencilBackFailOp = backface ? StencilOp(dc >> 23) : ds.stencilFrontFailOp;
    ds.stencilBackPassOp = backface ? StencilOp(dc >> 26) : ds.stencilFrontPassOp;
    ds.stencilBackDepthFailOp = backface ? StencilOp(dc >> 29) : ds.stencilFrontDepthFailOp;
    dkCmdBufBindDepthStencilState(cmdbuf_, &ds);
    if (ds.stencilTestEnable) {
        // DB_STENCILREFMASK(_BF): [7:0] ref, [15:8] compare mask, [23:16] write mask
        const uint32_t f = st.Reg(reg::DB_STENCILREFMASK), b = backface ? st.Reg(reg::DB_STENCILREFMASK_BF) : f;
        dkCmdBufSetStencil(cmdbuf_, DkFace_Front, uint8_t(f >> 16), uint8_t(f), uint8_t(f >> 8));
        dkCmdBufSetStencil(cmdbuf_, DkFace_Back, uint8_t(b >> 16), uint8_t(b), uint8_t(b >> 8));
    }

    // Colour / blending (CB_COLOR_CONTROL, CB_BLENDn_CONTROL, CB_TARGET_MASK)
    const uint32_t cc = st.Reg(reg::CB_COLOR_CONTROL);
    DkColorState cs;
    dkColorStateDefaults(&cs);
    cs.blendEnableMask = (cc >> 8) & 0xFF;
    dkCmdBufBindColorState(cmdbuf_, &cs);

    DkColorWriteState cw;
    dkColorWriteStateDefaults(&cw);
    cw.masks = ((cc >> 4) & 7) == 1 ? 0 : st.Reg(reg::CB_TARGET_MASK);   // SPECIAL_OP DISABLE -> no writes
    dkCmdBufBindColorWriteState(cmdbuf_, &cw);

    DkBlendState blends[8];
    for (uint32_t i = 0; i < 8; ++i) {
        const uint32_t b = st.Reg(reg::CB_BLEND0_CONTROL + i);
        DkBlendState& bs = blends[i];
        dkBlendStateDefaults(&bs);
        bs.srcColorBlendFactor = kBlendFactor[std::min<uint32_t>(b & 0x1F, 20)];
        bs.colorBlendOp = kBlendOp[std::min<uint32_t>((b >> 5) & 7, 4)];
        bs.dstColorBlendFactor = kBlendFactor[std::min<uint32_t>((b >> 8) & 0x1F, 20)];
        if (b & (1u << 29)) {
            bs.srcAlphaBlendFactor = kBlendFactor[std::min<uint32_t>((b >> 16) & 0x1F, 20)];
            bs.alphaBlendOp = kBlendOp[std::min<uint32_t>((b >> 21) & 7, 4)];
            bs.dstAlphaBlendFactor = kBlendFactor[std::min<uint32_t>((b >> 24) & 0x1F, 20)];
        } else {
            bs.srcAlphaBlendFactor = bs.srcColorBlendFactor;
            bs.alphaBlendOp = bs.colorBlendOp;
            bs.dstAlphaBlendFactor = bs.dstColorBlendFactor;
        }
    }
    dkCmdBufBindBlendStates(cmdbuf_, 0, blends, 8);
    dkCmdBufSetBlendConst(cmdbuf_, st.RegF(reg::CB_BLEND_RED), st.RegF(reg::CB_BLEND_RED + 1),
                          st.RegF(reg::CB_BLEND_RED + 2), st.RegF(reg::CB_BLEND_RED + 3));
}

bool DkRenderer::CreatePlaceholderTextures() {
    struct Spec {
        DkImageType type;
        DkImageFormat format;
        uint32_t layers;   // texels to fill (cube: 6 faces)
    };
    static constexpr Spec kSpecs[kNumPlaceholders] = {
        {DkImageType_1D, DkImageFormat_RGBA8_Unorm, 1},      {DkImageType_2D, DkImageFormat_RGBA8_Unorm, 1},
        {DkImageType_3D, DkImageFormat_RGBA8_Unorm, 1},      {DkImageType_CubemapArray, DkImageFormat_RGBA8_Unorm, 6},
        {DkImageType_2DArray, DkImageFormat_RGBA8_Unorm, 1}, {DkImageType_2D, DkImageFormat_ZF32, 1},
        {DkImageType_2DArray, DkImageFormat_ZF32, 1},
    };
    if (!descriptor_mem_) return false;
    auto* images = static_cast<DkImageDescriptor*>(dkMemBlockGetCpuAddr(descriptor_mem_));
    auto* samplers = reinterpret_cast<DkSamplerDescriptor*>(images + kMaxImageDescriptors);

    // The copies go out with the first frame. Texels: opaque white, and depth
    // 1.0 so shadow compares pass.
    BeginFrameIfNeeded();
    const UploadAlloc texels = Upload(64, 64);
    auto* t = static_cast<uint32_t*>(texels.cpu);
    for (uint32_t i = 0; i < 8; ++i) t[i] = 0xFFFFFFFFu;
    for (uint32_t i = 8; i < 16; ++i) t[i] = 0x3F800000u;
    for (uint32_t i = 0; i < kNumPlaceholders; ++i) {
        const Spec& sp = kSpecs[i];
        if (!CreateImage(placeholders_[i], 1, 1, sp.format, 0, sp.type, 1)) return false;
        DkImageView view;
        dkImageViewDefaults(&view, &placeholders_[i]);
        dkImageDescriptorInitialize(&images[i], &view, false, false);
        const DkCopyBuf src{texels.gpu + (sp.format == DkImageFormat_ZF32 ? 32 : 0), 0, 0};
        const DkImageRect rect{0, 0, 0, 1, 1, sp.layers};
        dkCmdBufCopyBufferToImage(cmdbuf_, &src, &view, &rect, 0);
    }
    dkCmdBufBarrier(cmdbuf_, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors);

    DkSampler smp;
    dkSamplerDefaults(&smp);
    smp.minFilter = smp.magFilter = DkFilter_Linear;
    dkSamplerDescriptorInitialize(&samplers[0], &smp);
    smp.compareEnable = true;
    smp.compareOp = DkCompareOp_Lequal;
    dkSamplerDescriptorInitialize(&samplers[1], &smp);
    return true;
}

void DkRenderer::BindStageResources(const GpuState& st, const ShaderMeta& m, DkStage stage,
                                    const TextureBindings& textures) {
    auto& mem = os::Mem();
    const bool vertex = m.stage == ShaderStage::Vertex;
    const uint32_t res_base = vertex ? kResVsBase : kResPsBase;
    // GX2 uniform block i (GX2Set*UniformBlock): guest address, size.
    auto block = [&](uint32_t i) { return st.Resource(res_base + kResUniformOffset + (i & 15)); };

    // uf block: the decompiler's own uniforms (Cemu's
    // VulkanRenderer::uniformData_updateUniformVars).
    if (m.uf_block_binding >= 0 && m.uf_block_size > 0) {
        const uint32_t size = AlignUp(uint32_t(m.uf_block_size), 16);
        const UploadAlloc a = Upload(size, DK_UNIFORM_BUF_ALIGNMENT);
        auto* u = static_cast<uint8_t*>(a.cpu);
        std::memset(u, 0, size);
        // ALU constants (GX2Set*UniformReg): VS at 0x400 dwords, PS at 0.
        const uint32_t* alu = st.RawRegs() + kAluConstBase + (vertex ? kAluConstVsBase : kAluConstPsBase);
        auto put_f = [&](int32_t off, std::initializer_list<float> v) {
            if (off >= 0) std::memcpy(u + off, v.begin(), v.size() * sizeof(float));
        };
        if (m.off_uniform_register >= 0)
            std::memcpy(u + m.off_uniform_register, alu, uint32_t(m.count_uniform_register) * 16);
        if (m.off_remapped >= 0) {
            for (const auto& e : m.remapped) {
                uint8_t* dst = u + m.off_remapped + e.mapped * 16;
                if (e.is_register) {
                    std::memcpy(dst, alu + e.index * 4, 16);
                } else {
                    // Uniform blocks are already little-endian (GX2 apps
                    // GX2EndianSwap them for the GPU): copied raw.
                    const auto res = block(e.bank);
                    if (res[0] && e.index * 16 + 16 <= res[1])
                        std::memcpy(dst, mem.Ptr<const uint8_t>(res[0] + e.index * 16), 16);
                }
            }
        }
        // Guest viewport size as Cemu keeps it (height = YSCALE / -0.5).
        const float vp_w = float(int32_t(st.RegF(reg::PA_CL_VPORT_XSCALE) * 2.0f));
        const float vp_h = float(int32_t(st.RegF(reg::PA_CL_VPORT_XSCALE + 2) * -2.0f));
        put_f(m.off_alpha_test_ref, {st.RegF(reg::SX_ALPHA_REF)});
        const float point = float(st.Reg(reg::PA_SU_POINT_SIZE) >> 16) / 8.0f;
        put_f(m.off_point_size, {point > 0.0f ? point : 1.0f / 8.0f});
        put_f(m.off_frag_coord_scale, {1.0f, 1.0f, vp_w, vp_h});
        put_f(m.off_window_to_clip, {vp_w != 0.0f ? 2.0f / vp_w : 0.0f, vp_h != 0.0f ? 2.0f / vp_h : 0.0f});
        for (int32_t off : m.off_tex_scale) put_f(off, {1.0f, 1.0f});
        // off_vertices_per_instance: stream-out only, left 0.
        dkCmdBufBindUniformBuffer(cmdbuf_, stage, uint32_t(m.uf_block_binding), a.gpu, size);
    }

    // Uniform buffers (FULL_CBANK shaders): GX2 uniform block i at its binding.
    // NOTE(perf): re-uploaded per draw; cache by range until GX2Invalidate.
    for (uint32_t i = 0; i < 16; ++i) {
        const int8_t binding = m.uniform_buffer_binding[i];
        if (binding < 0) continue;
        const auto res = block(i);
        const uint32_t size = std::min<uint32_t>(AlignUp(res[1], 16), DK_UNIFORM_BUF_MAX_SIZE);
        if (!res[0] || !size) continue;
        const DkGpuAddr gpu = UploadGuest(res[0], std::min(size, res[1]), size, DK_UNIFORM_BUF_ALIGNMENT);
        dkCmdBufBindUniformBuffer(cmdbuf_, stage, uint32_t(binding), gpu, size);
    }

    // Textures (PrepareTextures, before anything was bound for this draw).
    if (textures.count) dkCmdBufBindTextures(cmdbuf_, stage, 0, textures.handles, textures.count);
}

bool DkRenderer::SetupVertexInput(const GpuState& st, std::span<const latte::VertexAttrib> attribs, const ShaderMeta& vs) {
    // Cemu's Vulkan vertex input: each fetched attribute goes to the location
    // the shader gave its semantic, as raw unsigned integers.
    static constexpr DkVtxAttribSize kSize[3][4] = {
        {DkVtxAttribSize_1x8, DkVtxAttribSize_2x8, DkVtxAttribSize_3x8, DkVtxAttribSize_4x8},
        {DkVtxAttribSize_1x16, DkVtxAttribSize_2x16, DkVtxAttribSize_3x16, DkVtxAttribSize_4x16},
        {DkVtxAttribSize_1x32, DkVtxAttribSize_2x32, DkVtxAttribSize_3x32, DkVtxAttribSize_4x32},
    };
    DkVtxAttribState states[DK_MAX_VERTEX_ATTRIBS] = {};
    uint32_t num_attribs = 0;
    struct BufInfo {
        bool used = false, instanced = false;
    } bufs[DK_MAX_VERTEX_BUFFERS];

    for (const auto& a : attribs) {
        if (!a.components || a.buffer >= DK_MAX_VERTEX_BUFFERS) continue;
        const auto it = std::find_if(vs.attributes.begin(), vs.attributes.end(),
                                     [&](const ShaderMeta::Attribute& x) { return x.semantic == a.semantic; });
        if (it == vs.attributes.end() || it->location >= DK_MAX_VERTEX_ATTRIBS) continue;
        DkVtxAttribState& d = states[it->location];
        d.bufferId = a.buffer;
        d.isFixed = 0;
        d.offset = a.offset;
        d.size = kSize[a.bits == 8 ? 0 : a.bits == 16 ? 1 : 2][a.components - 1];
        d.type = DkVtxAttribType_Uint;
        bufs[a.buffer].used = true;
        bufs[a.buffer].instanced |= a.instanced;
    }
    // Locations the fetch shader does not feed: fixed zero.
    for (const auto& x : vs.attributes) num_attribs = std::max<uint32_t>(num_attribs, x.location + 1u);
    num_attribs = std::min<uint32_t>(num_attribs, DK_MAX_VERTEX_ATTRIBS);
    for (uint32_t i = 0; i < num_attribs; ++i) {
        if (states[i].size) continue;
        states[i].isFixed = 1;
        states[i].size = DkVtxAttribSize_4x32;
        states[i].type = DkVtxAttribType_Uint;
    }

    DkVtxBufferState buffer_states[DK_MAX_VERTEX_BUFFERS] = {};
    uint32_t num_buffers = 0;
    for (uint32_t b = 0; b < DK_MAX_VERTEX_BUFFERS; ++b) {
        if (!bufs[b].used) continue;
        const auto res = st.Resource(kResVertexBufferBase + b);
        const uint32_t addr = res[0], size = res[1], stride = res[2];
        if (!addr || !size) return false;
        buffer_states[b] = {stride, bufs[b].instanced ? 1u : 0u};
        num_buffers = b + 1;
        // Raw copy: the shader byte-swaps per the fetch instruction.
        // NOTE(perf): per-draw re-upload; see BindStageResources.
        dkCmdBufBindVtxBuffer(cmdbuf_, b, UploadGuest(addr, size, size, 16), size);
    }
    dkCmdBufBindVtxAttribState(cmdbuf_, states, num_attribs);
    dkCmdBufBindVtxBufferState(cmdbuf_, buffer_states, num_buffers);
    return true;
}

void DkRenderer::NoteShader(bool vertex, uint64_t base, bool found, uint64_t program_hash, uint64_t fetch_key,
                            uint64_t ps_input_key) {
    const uint64_t key = base ^ (vertex ? 0 : (1ull << 63));
    auto [it, inserted] = seen_shaders_.emplace(key, found);
    if (!inserted) return;
    // First sight of each shader: enough to compare misses with the Cemu cache.
    if (seen_shaders_.size() <= 256)
        SNX_INFO("shader", "%s %016llx %s (program %016llx, fetch %016llx, ps inputs %016llx)", vertex ? "VS" : "PS",
                 (unsigned long long)base, found ? "hit " : "MISS", (unsigned long long)program_hash,
                 (unsigned long long)fetch_key, (unsigned long long)ps_input_key);
}

void DkRenderer::Draw(const GpuState& st, const DrawCall& d, const FetchLayout* /*fetch*/) {
    BeginFrameIfNeeded();
    ++stats_.draws;

    // Identify the shaders the way Cemu does and look them up in the offline
    // cache; missing ones are harvested (.lsh) for the PC translator.
    auto& mem = os::Mem();
    const uint32_t* regs = st.RawRegs();
    const latte::BaseHashes ids = latte::ComputeBaseHashes(regs, mem.Base());
    if (!ids.ok) {
        ++stats_.draws_skipped;
        if (dump_active_)
            SNX_INFO("dump", "dropped draw (shader program missing): VS %08x+%u PS %08x+%u FS %08x+%u prim %u count %u",
                     regs[pm4::reg::SQ_PGM_START_VS] << 8, regs[pm4::reg::SQ_PGM_START_VS + 1] << 3,
                     regs[pm4::reg::SQ_PGM_START_PS] << 8, regs[pm4::reg::SQ_PGM_START_PS + 1] << 3,
                     regs[pm4::reg::SQ_PGM_START_FS] << 8, regs[pm4::reg::SQ_PGM_START_FS + 1] << 3, uint32_t(d.mode),
                     d.count);
        return;
    }
    FlushIfLow();
    KickIfManyBarriers();
    const CachedShader vs = shaders_->Find(ShaderStage::Vertex, ids.vertex, regs);
    const CachedShader ps = shaders_->Find(ShaderStage::Pixel, ids.pixel, regs);
    auto program = [&](uint32_t start_reg) {
        return std::span<const uint8_t>(mem.Ptr<const uint8_t>(regs[start_reg] << 8), regs[start_reg + 1] << 3);
    };
    if (!vs) {
        ++stats_.vs_misses;
        shaders_->Harvest(ShaderStage::Vertex, ids.vertex, regs, program(pm4::reg::SQ_PGM_START_FS),
                          program(pm4::reg::SQ_PGM_START_VS));
    }
    if (!ps) {
        ++stats_.ps_misses;
        shaders_->Harvest(ShaderStage::Pixel, ids.pixel, regs, {}, program(pm4::reg::SQ_PGM_START_PS));
    }
    NoteShader(true, ids.vertex, bool(vs), ids.vs_program, ids.fetch_key, ids.ps_input_key);
    NoteShader(false, ids.pixel, bool(ps), ids.ps_program, 0, ids.ps_input_key);
    if (!vs || !ps) {
        ++stats_.draws_skipped;
        if (dump_active_)
            SNX_INFO("dump", "skipped draw: VS %016llx %s, PS %016llx %s", (unsigned long long)ids.vertex,
                     vs ? "ok" : "MISSING", (unsigned long long)ids.pixel, ps ? "ok" : "MISSING");
        return;
    }
    ++stats_.draws_resolved;

    bool emulate = false;
    const DkPrimitive prim = TranslatePrimitive(uint32_t(d.mode), emulate);
    if (emulate) {   // GX2 Rects: Cemu expands them with a geometry shader; TODO
        ++stats_.draws_skipped;
        if (dump_active_) SNX_INFO("dump", "dropped draw (prim %u not supported) count %u", uint32_t(d.mode), d.count);
        return;
    }

    // Textures first: resolving them may upload, flush or reset the texture
    // pool, none of which may happen once this draw's state is bound.
    TextureBindings vs_tex, ps_tex;
    if (Describing()) debug_textures_.clear();
    for (int attempt = 0; attempt < 2; ++attempt) {
        const uint32_t resets = texture_resets_;
        PrepareTextures(st, *vs.meta, vs_tex);
        PrepareTextures(st, *ps.meta, ps_tex);
        if (resets == texture_resets_) break;   // handles from before a reset are stale
    }
    if (texture_uploads_pending_) {
        // New texture data from the copy engine: finish it before sampling.
        FullBarrier(DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors);
        texture_uploads_pending_ = rt_read_pending_ = descriptors_written_ = rt_written_ = false;
    } else if (rt_read_pending_) {
        // Render-to-texture: the fragments drawn so far must land first.
        dkCmdBufBarrier(cmdbuf_, DkBarrier_Fragments,
                        DkInvalidateFlags_Image | (descriptors_written_ ? DkInvalidateFlags_Descriptors : 0));
        rt_read_pending_ = descriptors_written_ = rt_written_ = false;
    } else if (descriptors_written_) {
        dkCmdBufBarrier(cmdbuf_, DkBarrier_None, DkInvalidateFlags_Descriptors);
        descriptors_written_ = false;
    }

    BindTargets(st);
    ApplyFixedFunction(st);
    const DkShader* stages[] = {vs.shader, ps.shader};
    dkCmdBufBindShaders(cmdbuf_, DkStageFlag_GraphicsMask, stages, 2);
    BindStageResources(st, *vs.meta, DkStage_Vertex, vs_tex);
    BindStageResources(st, *ps.meta, DkStage_Fragment, ps_tex);
    if (!SetupVertexInput(st, ids.attribs, *vs.meta)) {
        ++stats_.draws_skipped;
        return;
    }

    ++stats_.draws_issued;
    rt_written_ = true;
    if (Describing()) {
        const ColorTarget c0 = st.DecodeColorTarget(0);
        const DepthTarget db = st.DecodeDepthTarget();
        char buf[256];
        std::snprintf(buf, sizeof(buf),
                      "draw %u (frame %u): VS %016llx PS %016llx prim %u count %u inst %u %s | RT0 %08x %ux%u fmt %03x | "
                      "DB %08x %ux%u fmt %03x | textures: ",
                      stats_.draws_issued, stats_.frames, (unsigned long long)ids.vertex, (unsigned long long)ids.pixel,
                      uint32_t(d.mode), d.count, d.instances, d.indexed ? "indexed" : "auto", c0.enabled ? c0.base : 0,
                      c0.pitch, c0.height, c0.format, db.enabled ? db.base : 0, db.pitch, db.height, db.format);
        debug_op_ = buf + debug_textures_;
        if (dump_active_) SNX_INFO("dump", "%s", debug_op_.c_str());
    }
    if (!d.indexed) {
        dkCmdBufDraw(cmdbuf_, prim, d.count, d.instances, d.first_vertex, 0);
        DebugSync();
        return;
    }
    const uint32_t isize = d.index_32bit ? 4 : 2;
    const UploadAlloc ib = Upload(d.count * isize, 4);
    const void* src = mem.Ptr<const void>(d.index_addr);
    if (d.index_big_endian) {
        if (d.index_32bit) copy_swap32(ib.cpu, src, d.count);
        else copy_swap16(ib.cpu, src, d.count);
    } else {
        std::memcpy(ib.cpu, src, d.count * isize);
    }
    dkCmdBufBindIdxBuffer(cmdbuf_, d.index_32bit ? DkIdxFormat_Uint32 : DkIdxFormat_Uint16, ib.gpu);
    dkCmdBufDrawIndexed(cmdbuf_, prim, d.count, d.instances, 0, int32_t(d.first_vertex), 0);
    DebugSync();
}

} // namespace splatnx::gfx
