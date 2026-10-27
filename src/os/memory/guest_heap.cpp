// SPDX-License-Identifier: MIT
#include "os/memory/guest_heap.h"

#include <algorithm>

namespace splatnx::os {

namespace {
constexpr uint32_t kMinAlign = 4;

uint32_t AlignUp(uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); }
uint32_t AlignDown(uint32_t v, uint32_t a) { return v & ~(a - 1); }
uint32_t AbsAlign(int32_t align) {
    const uint32_t a = align < 0 ? uint32_t(-int64_t(align)) : uint32_t(align);
    return std::max(a, kMinAlign);
}
} // namespace

// ---------------------------------------------------------------------------
// ExpHeap
// ---------------------------------------------------------------------------
ExpHeap::ExpHeap(uint32_t base, uint32_t size) : base_(AlignUp(base, kMinAlign)), size_(0) {
    const uint32_t end = AlignDown(base + size, kMinAlign);
    size_ = end > base_ ? end - base_ : 0;
    if (size_) free_[base_] = size_;
}

void ExpHeap::InsertFree(uint32_t addr, uint32_t size) {
    auto next = free_.lower_bound(addr);
    // Merge with the following block.
    if (next != free_.end() && addr + size == next->first) {
        size += next->second;
        next = free_.erase(next);
    }
    // Merge with the preceding block.
    if (next != free_.begin()) {
        auto prev = std::prev(next);
        if (prev->first + prev->second == addr) {
            prev->second += size;
            return;
        }
    }
    free_.emplace_hint(next, addr, size);
}

uint32_t ExpHeap::Alloc(uint32_t size, int32_t align) {
    if (size == 0) size = 1;
    size = AlignUp(size, kMinAlign);
    const uint32_t a = AbsAlign(align);
    std::lock_guard lock(mutex_);

    if (align >= 0) {
        // First fit from the head.
        for (auto it = free_.begin(); it != free_.end(); ++it) {
            const uint32_t start = it->first, bsize = it->second;
            const uint32_t addr = AlignUp(start, a);
            if (addr < start || uint64_t(addr) + size > uint64_t(start) + bsize) continue;
            const uint32_t carved = addr + size - start;
            free_.erase(it);
            if (bsize > carved) InsertFree(start + carved, bsize - carved);
            used_[addr] = {start, carved, size};
            return addr;
        }
    } else {
        // First fit from the tail.
        for (auto it = free_.rbegin(); it != free_.rend(); ++it) {
            const uint32_t start = it->first, bsize = it->second;
            if (bsize < size) continue;
            const uint32_t addr = AlignDown(start + bsize - size, a);
            if (addr < start) continue;
            const uint32_t end = start + bsize;
            free_.erase(std::next(it).base());
            if (addr > start) InsertFree(start, addr - start);
            // Tail padding (when size is not a multiple of the alignment) stays
            // attached to the allocation so it returns on free.
            used_[addr] = {addr, end - addr, size};
            return addr;
        }
    }
    return 0;
}

bool ExpHeap::Free(uint32_t addr) {
    std::lock_guard lock(mutex_);
    auto it = used_.find(addr);
    if (it == used_.end()) return false;
    const Used u = it->second;
    used_.erase(it);
    InsertFree(u.block_start, u.block_size);
    return true;
}

uint32_t ExpHeap::AllocatableSize(int32_t align) const {
    const uint32_t a = AbsAlign(align);
    std::lock_guard lock(mutex_);
    uint32_t best = 0;
    for (const auto& [start, bsize] : free_) {
        const uint32_t addr = AlignUp(start, a);
        if (uint64_t(addr) >= uint64_t(start) + bsize) continue;
        best = std::max(best, AlignDown(start + bsize - addr, kMinAlign));
    }
    return best;
}

uint32_t ExpHeap::TotalFree() const {
    std::lock_guard lock(mutex_);
    uint32_t total = 0;
    for (const auto& [_, s] : free_) total += s;
    return total;
}

uint32_t ExpHeap::BlockSize(uint32_t addr) const {
    std::lock_guard lock(mutex_);
    auto it = used_.find(addr);
    return it == used_.end() ? 0 : it->second.size;
}

// ---------------------------------------------------------------------------
// FrmHeap
// ---------------------------------------------------------------------------
FrmHeap::FrmHeap(uint32_t base, uint32_t size) : base_(base), size_(size), head_(base), tail_(base + size) {}

uint32_t FrmHeap::Alloc(uint32_t size, int32_t align) {
    if (size == 0) size = 1;
    size = AlignUp(size, kMinAlign);
    const uint32_t a = AbsAlign(align);
    std::lock_guard lock(mutex_);
    if (align >= 0) {
        const uint32_t addr = AlignUp(head_, a);
        if (uint64_t(addr) + size > tail_) return 0;
        head_ = addr + size;
        return addr;
    }
    if (tail_ < size) return 0;
    const uint32_t addr = AlignDown(tail_ - size, a);
    if (addr < head_) return 0;
    tail_ = addr;
    return addr;
}

void FrmHeap::Free(uint32_t mode) {
    std::lock_guard lock(mutex_);
    if (mode & kFreeHead) head_ = base_;
    if (mode & kFreeTail) tail_ = base_ + size_;
}

uint32_t FrmHeap::AllocatableSize(int32_t align) const {
    const uint32_t a = AbsAlign(align);
    std::lock_guard lock(mutex_);
    const uint32_t addr = AlignUp(head_, a);
    return addr >= tail_ ? 0 : AlignDown(tail_ - addr, kMinAlign);
}

} // namespace splatnx::os
