// SPDX-License-Identifier: MIT
// GX2 HLE entry points: wiring between the HLE functions and the backend.
#pragma once

#include <cstdint>

namespace splatnx::gx2 {

class GpuBackend;

/// Install the renderer. Must be called before the game calls GX2Init.
void SetBackend(GpuBackend* backend);

/// Submit everything recorded on the main ring to the backend (GX2Flush
/// semantics). Thread-safe; guest threads serialise on one GPU lock.
void FlushRing();

/// Present callback hook so the platform layer can run the GamePad-screen
/// compositor and input overlay right before the swapchain present.
using PresentHook = void (*)();
void SetPresentHook(PresentHook hook);

} // namespace splatnx::gx2
