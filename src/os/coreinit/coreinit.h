// SPDX-License-Identifier: MIT
// Boot-time entry points into the coreinit HLE (called from platform main).
#pragma once

#include <cstdint>

namespace splatnx::assets { class Vfs; }

namespace splatnx::os {

/// Create the MEM1/MEM2/foreground base heaps and publish the default-heap
/// function pointer variables (coreinit data imports).
void InitCafeHeaps(uint32_t mem2_free_start, uint32_t mem2_end, uint32_t mem1_base, uint32_t mem1_size,
                   uint32_t fg_base, uint32_t fg_size);

/// File system backing FSOpenFile & co (must outlive the game).
void SetFileSystem(assets::Vfs* vfs);

/// Ask the game to quit (ProcUIProcessMessages starts returning EXITING).
void RequestGameExit();

} // namespace splatnx::os
