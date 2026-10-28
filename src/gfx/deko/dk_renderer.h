// SPDX-License-Identifier: MIT
// deko3d backend for the Latte/GX2 command stream.
//
// Frame model
//   * Two frames in flight. Each frame owns a slice of the command memory and
//     of the upload ring, and a fence; BeginFrame waits on that fence.
//   * The game renders into its own color buffers (surface cache: guest image
//     address -> DkImage). GX2CopyColorBufferToScanBuffer blits them into the
//     TV (1280x720) or DRC (854x480) scan images.
//   * GX2SwapScanBuffers composites TV + DRC into the swapchain image according
//     to the GamePad-screen layout (input/gamepad_screen.h) and presents.
//
// Draws use the offline-translated game shaders (shader_cache.h) with Cemu's
// Vulkan resource contract: a per-stage uf block (uniform registers, remapped
// uniforms, viewport helpers), GX2 uniform blocks as raw uniform buffers, and
// vertex attributes fetched as raw integers that the shader byte-swaps.
//
// What is still bring-up level (see docs/architecture.md, "GPU roadmap"):
//   textures (1x1 placeholders until detiling), surface allocator (bump only),
//   vertex/uniform buffer caching (re-uploaded per draw), rects, MSAA,
//   stream-out.
#pragma once

#include "gfx/deko/shader_cache.h"
#include "gfx/latte/shader_identity.h"
#include "gfx/gx2/gx2_state.h"

#include <deko3d.h>

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <tuple>
#include <unordered_map>

namespace splatnx::gfx {

/// Where the TV and DRC images go on the Switch screen (pixels, top-left origin).
struct CompositeLayout {
    struct Rect {
        uint32_t x = 0, y = 0, w = 0, h = 0;
    };
    bool tv_visible = true;
    Rect tv{0, 0, 1280, 720};
    bool drc_visible = false;
    Rect drc{};
    bool drc_on_top = true;   // false: TV drawn last (TV as picture-in-picture over DRC)
    // Virtual touch cursor (docked map mode), framebuffer pixels.
    bool cursor_visible = false;
    uint32_t cursor_x = 0, cursor_y = 0;
};

struct RendererStats {
    uint32_t frames = 0, draws = 0, draws_skipped = 0, clears = 0, scan_copies = 0;
    // Offline shader cache lookups per draw (both stages found = resolved).
    uint32_t draws_resolved = 0, vs_misses = 0, ps_misses = 0;
    uint32_t draws_issued = 0;   // actually sent to the GPU
    uint32_t flushes = 0;        // mid-frame submissions (FlushIfLow)
};

class DkRenderer final : public gx2::GpuBackend {
public:
    static constexpr uint32_t kFbWidth = 1280, kFbHeight = 720;
    static constexpr uint32_t kTvWidth = 1280, kTvHeight = 720;
    static constexpr uint32_t kDrcWidth = 854, kDrcHeight = 480;

    DkRenderer() = default;
    ~DkRenderer() override;

    bool Init(const std::string& shader_cache_path, const std::string& harvest_path);
    void Shutdown();

    void SetLayoutProvider(std::function<CompositeLayout()> provider) { layout_provider_ = std::move(provider); }
    [[nodiscard]] const RendererStats& Stats() const { return stats_; }

    /// Bootstrap/testing helper: fill a scan image with a solid colour.
    void FillScanBuffer(gx2::ScanTarget target, float r, float g, float b);

    // --- gx2::GpuBackend ---------------------------------------------------
    void Draw(const gx2::GpuState& state, const gx2::DrawCall& draw, const gx2::FetchLayout* fetch) override;
    void ClearColor(const gx2::ColorBuffer& cb, const float rgba[4]) override;
    void ClearDepthStencil(const gx2::DepthBuffer& db, uint32_t flags, float depth, uint8_t stencil) override;
    void CopyToScanBuffer(const gx2::ColorBuffer& cb, gx2::ScanTarget target) override;
    void SwapScanBuffers() override;
    void Invalidate(uint32_t mode, uint32_t addr, uint32_t size) override;

private:
    struct Surface {
        DkImage image;
        DkImageFormat format;
        uint32_t width, height;
    };

    struct UploadAlloc {
        void* cpu;
        DkGpuAddr gpu;
    };

    static void CmdBufAddMem(void* userdata, DkCmdBuf cmdbuf, size_t min_req_size);

    void BeginFrameIfNeeded();
    /// Submit what is recorded so far and wait for the GPU when the frame's
    /// command memory or upload ring is running low (before a draw).
    void FlushIfLow();
    void BindDescriptorSets();
    bool CreateImage(DkImage& out, uint32_t w, uint32_t h, DkImageFormat fmt, uint32_t flags,
                     DkImageType type = DkImageType_2D, uint32_t depth = 1);
    bool CreatePlaceholderTextures();
    Surface* GetSurface(uint32_t guest_addr, uint32_t pitch, uint32_t height, uint32_t gx2_format, bool depth);
    UploadAlloc Upload(uint32_t size, uint32_t align);
    void BindTargets(const gx2::GpuState& state);
    void ApplyFixedFunction(const gx2::GpuState& state);
    void BindStageResources(const gx2::GpuState& state, const ShaderMeta& meta, DkStage stage);
    bool SetupVertexInput(const gx2::GpuState& state, std::span<const latte::VertexAttrib> attribs,
                          const ShaderMeta& vs);

    DkDevice device_ = nullptr;
    DkQueue queue_ = nullptr;
    DkCmdBuf cmdbuf_ = nullptr;
    DkSwapchain swapchain_ = nullptr;

    DkMemBlock fb_mem_ = nullptr;          // swapchain + scan images
    DkMemBlock surface_mem_ = nullptr;     // game render targets (bump allocated)
    DkMemBlock cmd_mem_ = nullptr;         // command memory, split per frame
    DkMemBlock upload_mem_ = nullptr;      // per-frame upload ring (vertex/index/uniform)

    std::array<DkImage, 2> framebuffers_{};
    DkImage tv_image_{}, drc_image_{};

    uint32_t surface_used_ = 0, surface_size_ = 0;
    // Keyed by guest address *and* shape: the game aliases render targets of
    // different sizes/formats on the same memory (MEM1). Contents are not
    // shared between aliases yet.
    using SurfaceKey = std::tuple<uint32_t, uint32_t, uint32_t, uint32_t>;   // addr, w, h, DkImageFormat
    std::map<SurfaceKey, std::unique_ptr<Surface>> surfaces_;

    static constexpr uint32_t kCmdChunk = 64 * 1024;
    uint32_t cmd_size_ = 0, cmd_cursor_ = 0;          // within the current frame's half
    uint32_t upload_size_ = 0, upload_cursor_ = 0;    // within the current frame's half

    std::array<DkFence, 2> fences_{};
    std::array<bool, 2> fence_pending_{};   // fence signalled at least once
    uint32_t frame_slot_ = 0;
    bool in_frame_ = false;
    bool targets_dirty_ = true;

    std::unique_ptr<ShaderCache> shaders_;
    // Distinct shaders seen so far (stage-tagged base hash -> found in cache).
    std::unordered_map<uint64_t, bool> seen_shaders_;
    void NoteShader(bool vertex, uint64_t base, bool found, uint64_t program_hash, uint64_t fetch_key,
                    uint64_t ps_input_key);

    // 1x1 placeholder textures, one per sampler type the translated shaders
    // declare (Cemu E_DIM), plus depth ones for shadow samplers.
    enum Placeholder : uint32_t { kTex1D, kTex2D, kTex3D, kTexCubeArray, kTex2DArray, kTexDepth2D, kTexDepth2DArray,
                                  kNumPlaceholders };
    std::array<DkImage, kNumPlaceholders> placeholders_{};
    DkMemBlock descriptor_mem_ = nullptr;   // image descriptors, then 2 samplers (plain, depth compare)
    std::function<CompositeLayout()> layout_provider_;
    RendererStats stats_;
};

} // namespace splatnx::gfx
