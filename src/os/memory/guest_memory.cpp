// SPDX-License-Identifier: MIT
#include "os/memory/guest_memory.h"

#include "common/log.h"

#include <switch.h>

#include <cstdlib>
#include <mutex>

extern "C" {
// Consumed by RebrewU-generated code (see os/hle/guest_abi.h).
uint8_t* rebrewu_mem_base = nullptr;
size_t rebrewu_mem_size = 0;
}

namespace splatnx::os {

GuestMemory& GuestMemory::Get() {
    static GuestMemory instance;
    return instance;
}

bool GuestMemory::Init() {
    if (base_) return true;

    virtmemLock();
    void* addr = virtmemFindCodeMemory(memmap::kWindowSize, 0x200000);
    VirtmemReservation* rv = addr ? virtmemAddReservation(addr, memmap::kWindowSize) : nullptr;
    virtmemUnlock();
    if (!rv) {
        SNX_ERROR("mem", "could not reserve a 4 GiB guest window");
        return false;
    }
    base_ = static_cast<uint8_t*>(addr);
    reservation_ = rv;
    rebrewu_mem_base = base_;
    rebrewu_mem_size = memmap::kWindowSize;
    SNX_INFO("mem", "guest window at %p", addr);
    return true;
}

bool GuestMemory::Commit(const memmap::Region& region, uint32_t size) {
    size = (size + memmap::kPageSize - 1) & ~(memmap::kPageSize - 1);
    if (!base_ || size == 0 || size > region.size || mapping_count_ >= kMaxMappings) return false;

    void* backing = std::aligned_alloc(memmap::kPageSize, size);
    if (!backing) {
        SNX_ERROR("mem", "out of host memory committing %s (%u MiB) — title-takeover mode?", region.name,
                  size >> 20);
        return false;
    }

    const u64 dst = reinterpret_cast<u64>(base_) + region.base;
    const Handle self = envGetOwnProcessHandle();
    Result rc = svcMapProcessCodeMemory(self, dst, reinterpret_cast<u64>(backing), size);
    if (R_SUCCEEDED(rc)) rc = svcSetProcessMemoryPermission(self, dst, size, Perm_Rw);
    if (R_FAILED(rc)) {
        SNX_ERROR("mem", "mapping %s failed: 0x%x", region.name, rc);
        std::free(backing);
        return false;
    }
    std::memset(reinterpret_cast<void*>(dst), 0, size);

    mappings_[mapping_count_++] = {region.base, size, backing};
    SNX_INFO("mem", "committed %-8s 0x%08x-0x%08x (%u MiB)", region.name, region.base, region.base + size,
             size >> 20);
    return true;
}

void GuestMemory::Shutdown() {
    const Handle self = envGetOwnProcessHandle();
    for (int i = mapping_count_ - 1; i >= 0; --i) {
        const Mapping& m = mappings_[i];
        const u64 dst = reinterpret_cast<u64>(base_) + m.guest_base;
        svcUnmapProcessCodeMemory(self, dst, reinterpret_cast<u64>(m.backing), m.size);
        std::free(m.backing);
    }
    mapping_count_ = 0;
    if (reservation_) {
        virtmemLock();
        virtmemRemoveReservation(static_cast<VirtmemReservation*>(reservation_));
        virtmemUnlock();
        reservation_ = nullptr;
    }
    base_ = nullptr;
    rebrewu_mem_base = nullptr;
}

bool GuestMemory::IsCommitted(uint32_t addr, uint32_t size) const {
    for (int i = 0; i < mapping_count_; ++i) {
        const Mapping& m = mappings_[i];
        if (addr >= m.guest_base && uint64_t(addr) + size <= uint64_t(m.guest_base) + m.size) return true;
    }
    return false;
}

uint64_t GuestMemory::CommittedEnd(uint32_t addr) const {
    for (int i = 0; i < mapping_count_; ++i) {
        const Mapping& m = mappings_[i];
        if (addr >= m.guest_base && uint64_t(addr) < uint64_t(m.guest_base) + m.size) return uint64_t(m.guest_base) + m.size;
    }
    return 0;
}

uint32_t GuestMemory::RuntimeAlloc(uint32_t size, uint32_t align) {
    static std::mutex mutex;   // heaps/threads may be created from any guest thread
    std::lock_guard lock(mutex);
    const uint32_t addr = (runtime_cursor_ + align - 1) & ~(align - 1);
    if (addr + size > memmap::kRuntime.base + memmap::kRuntime.size) {
        SNX_ERROR("mem", "runtime region exhausted");
        return 0;
    }
    runtime_cursor_ = addr + size;
    return addr;
}

} // namespace splatnx::os
