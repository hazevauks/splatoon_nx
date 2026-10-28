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

constexpr uint32_t kSurfacePoolSize = 192u << 20;   // render targets
constexpr uint32_t kCmdMemSize = 4u << 20;           // 2 x 2 MiB
constexpr uint32_t kUploadSize = 64u << 20;          // 2 x 32 MiB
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

} // namespace

DkRenderer::~DkRenderer() { Shutdown(); }

// ---------------------------------------------------------------------------
// Init / shutdown
// ---------------------------------------------------------------------------
bool DkRenderer::Init(const std::string& shader_cache_path, const std::string& harvest_path) {
    DkDeviceMaker dev_maker;
    dkDeviceMakerDefaults(&dev_maker);
    // Match GX2's GL conventions so viewports/depth need no rewriting:
    // clip-space z in [-1,1] and a lower-left window origin.
    dev_maker.flags = DkDeviceFlags_DepthMinusOneToOne | DkDeviceFlags_OriginLowerLeft;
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
    fallback_loaded_ = shaders_->LoadDksh("romfs:/shaders/splatnx_fallback_vsh.dksh", fallback_vs_) &&
                       shaders_->LoadDksh("romfs:/shaders/splatnx_fallback_fsh.dksh", fallback_ps_);
    if (!fallback_loaded_) SNX_WARN("gfx", "fallback shaders missing from RomFS");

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
    for (DkMemBlock m : {upload_mem_, cmd_mem_, surface_mem_, fb_mem_})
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
        // Out of command memory for this frame: the frame is pathological;
        // a production version flushes mid-frame here.
        SNX_ERROR("gfx", "command memory exhausted this frame");
        self->cmd_cursor_ = 0;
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
    dkCmdBufClear(cmdbuf_);
    CmdBufAddMem(this, cmdbuf_, kCmdChunk);
    in_frame_ = true;
    targets_dirty_ = true;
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

bool DkRenderer::CreateImage(DkImage& out, uint32_t w, uint32_t h, DkImageFormat fmt, uint32_t flags) {
    DkImageLayoutMaker lm;
    dkImageLayoutMakerDefaults(&lm, device_);
    lm.flags = flags;
    lm.format = fmt;
    lm.dimensions[0] = w;
    lm.dimensions[1] = h;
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

DkRenderer::Surface* DkRenderer::GetSurface(uint32_t guest_addr, uint32_t width, uint32_t height, uint32_t gx2_format) {
    auto it = surfaces_.find(guest_addr);
    const SurfaceFormatInfo fi = TranslateSurfaceFormat(gx2_format);
    if (fi.dk == DkImageFormat_None) {
        SNX_WARN("gfx", "unsupported surface format 0x%03x", gx2_format);
        return nullptr;
    }
    if (it != surfaces_.end()) {
        Surface* s = it->second.get();
        if (s->width == width && s->height == height && s->format == fi.dk) return s;
        // Same memory reused with a different shape: leak the old image (bump
        // allocator) and create a new one. TODO: real allocator / aliasing.
    }
    auto s = std::make_unique<Surface>();
    const uint32_t flags = DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine | DkImageFlags_HwCompression;
    if (!CreateImage(s->image, width, height, fi.dk, flags)) return nullptr;
    s->format = fi.dk;
    s->width = width;
    s->height = height;
    Surface* raw = s.get();
    surfaces_[guest_addr] = std::move(s);
    return raw;
}

// ---------------------------------------------------------------------------
// GpuBackend
// ---------------------------------------------------------------------------
void DkRenderer::ClearColor(const ColorBuffer& cb, const float rgba[4]) {
    BeginFrameIfNeeded();
    const auto& s = cb.surface;
    Surface* surf = GetSurface(s.image, s.width, s.height, s.format);
    if (!surf) return;
    DkImageView view;
    dkImageViewDefaults(&view, &surf->image);
    dkCmdBufBindRenderTarget(cmdbuf_, &view, nullptr);
    const DkScissor full{0, 0, surf->width, surf->height};
    dkCmdBufSetScissors(cmdbuf_, 0, &full, 1);
    dkCmdBufClearColorFloat(cmdbuf_, 0, DkColorMask_RGBA, rgba[0], rgba[1], rgba[2], rgba[3]);
    targets_dirty_ = true;
    ++stats_.clears;
}

void DkRenderer::ClearDepthStencil(const DepthBuffer& db, uint32_t flags, float depth, uint8_t stencil) {
    BeginFrameIfNeeded();
    const auto& s = db.surface;
    Surface* surf = GetSurface(s.image, s.width, s.height, s.format);
    if (!surf) return;
    DkImageView view;
    dkImageViewDefaults(&view, &surf->image);
    dkCmdBufBindRenderTargets(cmdbuf_, nullptr, 0, &view);
    const DkScissor full{0, 0, surf->width, surf->height};
    dkCmdBufSetScissors(cmdbuf_, 0, &full, 1);
    dkCmdBufClearDepthStencil(cmdbuf_, flags & kClearDepth, depth, (flags & kClearStencil) ? 0xFF : 0, stencil);
    targets_dirty_ = true;
    ++stats_.clears;
}

void DkRenderer::CopyToScanBuffer(const ColorBuffer& cb, ScanTarget target) {
    BeginFrameIfNeeded();
    const auto& s = cb.surface;
    Surface* surf = GetSurface(s.image, s.width, s.height, s.format);
    if (!surf) return;
    const bool tv = target == ScanTarget::TV;
    DkImageView src, dst;
    dkImageViewDefaults(&src, &surf->image);
    dkImageViewDefaults(&dst, tv ? &tv_image_ : &drc_image_);
    const DkImageRect src_rect = Rect(0, 0, surf->width, surf->height);
    const DkImageRect dst_rect = tv ? Rect(0, 0, kTvWidth, kTvHeight) : Rect(0, 0, kDrcWidth, kDrcHeight);
    // GX2 renders with a GL lower-left origin; scan-out is top-down. (verify on hardware)
    dkCmdBufBlitImage(cmdbuf_, &src, &src_rect, &dst, &dst_rect, DkBlitFlag_FilterLinear | DkBlitFlag_FlipY, 0);
    ++stats_.scan_copies;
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
    if (stats_.frames % 300 == 0 && stats_.draws) {
        size_t hits = 0;
        for (const auto& [key, found] : seen_shaders_) hits += found;
        SNX_INFO("shader", "frame %u: %zu/%zu distinct shaders in cache; draws %u resolved, %u VS / %u PS misses",
                 stats_.frames, hits, seen_shaders_.size(), stats_.draws_resolved, stats_.vs_misses, stats_.ps_misses);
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
        // dark centre). Scissor y is in window space, which is lower-left
        // origin on this device, hence the flip. (verify on hardware)
        dkCmdBufBarrier(cmdbuf_, DkBarrier_Fragments, 0);
        auto box = [&](uint32_t half, float c) {
            const uint32_t x = layout.cursor_x > half ? layout.cursor_x - half : 0;
            const uint32_t y = layout.cursor_y > half ? layout.cursor_y - half : 0;
            const DkScissor sc{x, kFbHeight - std::min(kFbHeight, y + 2 * half), 2 * half, 2 * half};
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

    frame_slot_ ^= 1;
    in_frame_ = false;
    ++stats_.frames;
}

void DkRenderer::Invalidate(uint32_t mode, uint32_t addr, uint32_t size) {
    // TODO: texture cache + static vertex/uniform buffer cache keyed on guest
    // ranges; GX2Invalidate is the signal that CPU-written data changed.
    (void)mode;
    (void)addr;
    (void)size;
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
        Surface* s = GetSurface(t.base, t.pitch, t.height, t.format);
        if (!s) break;
        dkImageViewDefaults(&color_views[num_color], &s->image);
        color_ptrs[num_color] = &color_views[num_color];
        ++num_color;
    }
    DkImageView depth_view;
    const DkImageView* depth_ptr = nullptr;
    const DepthTarget d = state.DecodeDepthTarget();
    if (d.enabled) {
        const uint32_t gx2_fmt = d.format == 7 ? 0x81C : 0x011;
        if (Surface* s = GetSurface(d.base, d.pitch, d.height, gx2_fmt)) {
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
    dkCmdBufBindRasterizerState(cmdbuf_, &rs);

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

void DkRenderer::BindUniformBlocks(const GpuState& st, DkStage stage, uint32_t resource_base) {
    // Uniform blocks are big-endian float/int words in guest memory: copy and
    // swap 32-bit words into the upload ring. Binding i == GX2 location i (the
    // shader translator emits `layout(binding = i)` accordingly).
    // NOTE(perf): hottest path after draw setup. Cache by (addr, size) and
    // reuse until GX2Invalidate(UNIFORM_BLOCK) touches the range.
    for (uint32_t i = 0; i < 14; ++i) {
        const auto res = st.Resource(resource_base + kResUniformOffset + i);
        const uint32_t addr = res[0], size = res[1];
        if (!addr || !size) continue;
        const UploadAlloc a = Upload(AlignUp(size, 16), DK_UNIFORM_BUF_ALIGNMENT);
        copy_swap32(a.cpu, os::Mem().Ptr<const uint8_t>(addr), size / 4);
        dkCmdBufBindUniformBuffer(cmdbuf_, stage, i, a.gpu, AlignUp(size, 16));
    }
}

bool DkRenderer::SetupVertexInput(const GpuState& st, const FetchLayout& fetch) {
    DkVtxAttribState attribs[32] = {};
    uint32_t num_attribs = 0;
    struct BufInfo {
        bool used = false;
        uint32_t stride = 0, divisor = 0;
    } bufs[16];

    for (const AttribStream& s : fetch.streams) {
        const uint32_t loc = s.location, buf = s.buffer;
        AttribFormatInfo fi;
        if (loc >= 32 || buf >= 16 || !TranslateAttribFormat(s.format, fi)) continue;
        DkVtxAttribState& a = attribs[loc];
        a.bufferId = buf;
        a.isFixed = 0;
        a.offset = s.offset;
        a.size = fi.size;
        a.type = fi.type;
        num_attribs = std::max(num_attribs, loc + 1);
        bufs[buf].used = true;
        if (uint32_t(s.index_type) == 1) bufs[buf].divisor = std::max<uint32_t>(1, s.alu_divisor);
    }
    // Unused locations below the highest one: fixed zero inputs.
    for (uint32_t i = 0; i < num_attribs; ++i) {
        if (!attribs[i].size) {
            attribs[i].isFixed = 1;
            attribs[i].size = DkVtxAttribSize_1x32;
            attribs[i].type = DkVtxAttribType_Float;
        }
    }

    DkVtxBufferState buffer_states[16] = {};
    uint32_t num_buffers = 0;
    for (uint32_t b = 0; b < 16; ++b) {
        if (!bufs[b].used) continue;
        const auto res = st.Resource(kResVertexBufferBase + b);
        const uint32_t addr = res[0], size = res[1], stride = res[2];
        if (!addr || !size) return false;
        buffer_states[b] = {stride, bufs[b].divisor};
        num_buffers = std::max(num_buffers, b + 1);

        // Copy, then swap each attribute in place with its own granularity
        // (interleaved buffers mix 32-bit floats with 8-bit colours).
        // NOTE(perf): per-draw re-upload; see BindUniformBlocks.
        const UploadAlloc a = Upload(size, 16);
        auto* dst = static_cast<uint8_t*>(a.cpu);
        std::memcpy(dst, os::Mem().Ptr<const uint8_t>(addr), size);
        const uint32_t count = stride ? size / stride : 1;
        for (const AttribStream& s : fetch.streams) {
            AttribFormatInfo fi;
            if (uint32_t(s.buffer) != b || !TranslateAttribFormat(s.format, fi) || fi.swap_unit == 1) continue;
            if (uint32_t(s.endian_swap) == 0) continue;   // GX2_ENDIAN_SWAP_NONE
            for (uint32_t v = 0; v < count; ++v) {
                uint8_t* p = dst + v * stride + uint32_t(s.offset);
                if (p + fi.bytes > dst + size) break;
                if (fi.swap_unit == 4) swap32_inplace(p, fi.bytes / 4);
                else for (uint32_t k = 0; k < fi.bytes; k += 2) std::swap(p[k], p[k + 1]);
            }
        }
        dkCmdBufBindVtxBuffer(cmdbuf_, b, a.gpu, size);
    }
    dkCmdBufBindVtxAttribState(cmdbuf_, attribs, num_attribs);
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

void DkRenderer::Draw(const GpuState& st, const DrawCall& d, const FetchLayout* fetch) {
    BeginFrameIfNeeded();
    ++stats_.draws;

    if (!fetch) {
        ++stats_.draws_skipped;
        return;
    }
    // Identify the shaders the way Cemu does and look them up in the offline
    // cache; missing ones are harvested (.lsh) for the PC translator.
    auto& mem = os::Mem();
    const uint32_t* regs = st.RawRegs();
    const latte::BaseHashes ids = latte::ComputeBaseHashes(regs, mem.Base());
    if (!ids.ok) {
        ++stats_.draws_skipped;
        return;
    }
    const CachedShader vs_entry = shaders_->Find(ShaderStage::Vertex, ids.vertex, regs);
    const CachedShader ps_entry = shaders_->Find(ShaderStage::Pixel, ids.pixel, regs);
    auto program = [&](uint32_t start_reg) {
        return std::span<const uint8_t>(mem.Ptr<const uint8_t>(regs[start_reg] << 8), regs[start_reg + 1] << 3);
    };
    if (!vs_entry) {
        ++stats_.vs_misses;
        shaders_->Harvest(ShaderStage::Vertex, ids.vertex, regs, program(pm4::reg::SQ_PGM_START_FS),
                          program(pm4::reg::SQ_PGM_START_VS));
    }
    if (!ps_entry) {
        ++stats_.ps_misses;
        shaders_->Harvest(ShaderStage::Pixel, ids.pixel, regs, {}, program(pm4::reg::SQ_PGM_START_PS));
    }
    NoteShader(true, ids.vertex, bool(vs_entry), ids.vs_program, ids.fetch_key, ids.ps_input_key);
    NoteShader(false, ids.pixel, bool(ps_entry), ids.ps_program, 0, ids.ps_input_key);
    if (vs_entry && ps_entry) ++stats_.draws_resolved;

    // Binding the translated shaders' resources (uf block, uniform buffers,
    // raw vertex attributes, textures — ShaderMeta) comes next; until then
    // draws are only identified, or drawn flat with the debug fallback.
    if (!debug_draw_missing_) {
        ++stats_.draws_skipped;
        return;
    }
    const DkShader* vs = &fallback_vs_;
    const DkShader* ps = &fallback_ps_;

    BindTargets(st);
    ApplyFixedFunction(st);
    const DkShader* stages[] = {vs, ps};
    dkCmdBufBindShaders(cmdbuf_, DkStageFlag_GraphicsMask, stages, 2);
    BindUniformBlocks(st, DkStage_Vertex, kResVsBase);
    BindUniformBlocks(st, DkStage_Fragment, kResPsBase);
    // TODO: textures — detile (AddrLib macro tiling), upload once, build image
    // + sampler descriptor sets, dkCmdBufBindTextures.
    if (!SetupVertexInput(st, *fetch)) {
        ++stats_.draws_skipped;
        return;
    }

    bool emulate = false;
    const DkPrimitive prim = TranslatePrimitive(uint32_t(d.mode), emulate);
    if (emulate) {   // GX2 Rects: TODO expand on the CPU / geometry shader
        ++stats_.draws_skipped;
        return;
    }
    if (!d.indexed) {
        dkCmdBufDraw(cmdbuf_, prim, d.count, d.instances, d.first_vertex, 0);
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
}

} // namespace splatnx::gfx
