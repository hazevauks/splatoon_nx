// SPDX-License-Identifier: MIT
// Cafe MEM heaps (expanded heap / frame heap) managing *guest* address ranges.
//
// On Cafe the heap bookkeeping lives inside the managed memory (block headers
// before every allocation). We keep it host-side instead:
//   + no header bytes the game could corrupt, no BE header parsing per op
//   + O(log n) free-list operations via std::map
//   - games that walk heap internals (MEMVisitAllocatedForExpHeap, debug
//     tools) see nothing — Splatoon does not import those.
//
// Platform-independent (std::mutex), so it is unit-tested on the host.
#pragma once

#include <cstdint>
#include <map>
#include <mutex>

namespace splatnx::os {

/// MEMExpHeap equivalent. Alignment semantics follow Cafe:
///   align > 0  -> allocate from the head (lowest address) of free space
///   align < 0  -> allocate from the tail (highest address), |align| bytes
/// Minimum alignment is 4; returned sizes are rounded to 4 bytes.
class ExpHeap {
public:
    ExpHeap(uint32_t base, uint32_t size);

    uint32_t Alloc(uint32_t size, int32_t align);
    bool Free(uint32_t addr);
    /// Largest block allocatable with the given alignment.
    [[nodiscard]] uint32_t AllocatableSize(int32_t align) const;
    [[nodiscard]] uint32_t TotalFree() const;
    [[nodiscard]] uint32_t Base() const { return base_; }
    [[nodiscard]] uint32_t Size() const { return size_; }
    /// Size of the allocation at `addr` (0 if not allocated here).
    [[nodiscard]] uint32_t BlockSize(uint32_t addr) const;

private:
    struct Used {
        uint32_t block_start;   // start of the carved free-list block (<= addr)
        uint32_t block_size;    // carved bytes (padding + payload)
        uint32_t size;          // requested payload size
    };
    void InsertFree(uint32_t addr, uint32_t size);   // coalesces neighbours

    uint32_t base_, size_;
    mutable std::mutex mutex_;
    std::map<uint32_t, uint32_t> free_;   // addr -> size
    std::map<uint32_t, Used> used_;       // payload addr -> info
};

/// MEMFrmHeap equivalent: bump allocation from both ends, freed in bulk.
class FrmHeap {
public:
    enum FreeMode : uint32_t { kFreeHead = 1, kFreeTail = 2, kFreeAll = 3 };

    FrmHeap(uint32_t base, uint32_t size);

    uint32_t Alloc(uint32_t size, int32_t align);
    void Free(uint32_t mode);
    [[nodiscard]] uint32_t AllocatableSize(int32_t align) const;
    [[nodiscard]] uint32_t Base() const { return base_; }
    [[nodiscard]] uint32_t Size() const { return size_; }

private:
    uint32_t base_, size_;
    uint32_t head_, tail_;
    mutable std::mutex mutex_;
};

} // namespace splatnx::os
