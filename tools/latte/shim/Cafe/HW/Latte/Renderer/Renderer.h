// SPDX-License-Identifier: MIT
// Shim for Cemu's Renderer.h: the decompiler only asks which backend it
// targets. The translator emits for Vulkan-style GLSL (see tools/latte).
#pragma once
enum class RendererAPI { OpenGL, Vulkan, Metal, Deko3D, MAX };
class Renderer {
public:
    explicit Renderer(RendererAPI api) : api_(api) {}
    RendererAPI GetType() const { return api_; }
    void SetType(RendererAPI api) { api_ = api; }

private:
    RendererAPI api_;
};
extern Renderer* g_renderer;
