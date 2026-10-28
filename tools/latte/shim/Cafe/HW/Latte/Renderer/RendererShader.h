// SPDX-License-Identifier: MIT
// Shim for Cemu's RendererShader.h (shader stage enum only).
#pragma once
class RendererShader {
public:
    enum class ShaderType { kVertex, kFragment, kGeometry };
    virtual ~RendererShader() = default;
};
