// SPDX-License-Identifier: MIT
// Guest memory window (Switch implementation).
//
// Wii U guest pointers are 32-bit. We reserve a 4 GiB window of host virtual
// address space and alias real heap memory into the regions of
// os/memory/memory_map.h, so that guest address `a` is simply `base + a`.
// Recompiled code uses that flat mapping through `rebrewu_mem_base`.
//
// Horizon specifics:
//   * The window comes from virtmemFindCodeMemory()+virtmemAddReservation():
//     it is free address space in the process' ASLR region, large enough
//     for 4 GiB on the 39-bit address space applications get.
//   * Backing: memory from the libnx heap (aligned_alloc) is moved into the
//     window with svcMapProcessCodeMemory and made RW with
//     svcSetProcessMemoryPermission. After this the *source* range is no
//     longer CPU-accessible — only the window address may be used.
//   * Requires the NRO to run in title-takeover mode (hold R on a game in
//     hbmenu): applet mode only has ~440 MiB of heap.
#pragma once

#include "common/bswap.h"
#include "os/memory/memory_map.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace splatnx::os {

class GuestMemory {
public:
    static GuestMemory& Get();

    /// Reserve the 4 GiB window. Must run before anything touches guest memory.
    bool Init();
    /// Back [region.base, region.base + size) with zeroed RW memory.
    bool Commit(const memmap::Region& region, uint32_t size);
    void Shutdown();

    [[nodiscard]] uint8_t* Base() const { return base_; }
    [[nodiscard]] bool IsCommitted(uint32_t addr, uint32_t size) const;
    /// End (exclusive) of the committed mapping holding `addr`, or 0.
    [[nodiscard]] uint64_t CommittedEnd(uint32_t addr) const;

    /// Host pointer for a guest address (no checks; 0 maps to nullptr).
    template <typename T = uint8_t>
    [[nodiscard]] T* Ptr(uint32_t guest_addr) const {
        return guest_addr ? reinterpret_cast<T*>(base_ + guest_addr) : nullptr;
    }

    /// Guest address of a host pointer that lies inside the window.
    [[nodiscard]] uint32_t ToGuest(const void* host) const {
        return host ? uint32_t(static_cast<const uint8_t*>(host) - base_) : 0;
    }

    template <typename T>
    [[nodiscard]] T Read(uint32_t addr) const {
        T v;
        std::memcpy(&v, base_ + addr, sizeof(T));
        return from_be(v);
    }

    template <typename T>
    void Write(uint32_t addr, T v) const {
        v = to_be(v);
        std::memcpy(base_ + addr, &v, sizeof(T));
    }

    /// Bump allocator in the RUNTIME region for host-owned guest objects
    /// (data imports, the main thread's OSThread, heap descriptors, ...).
    /// Never freed; total use is a few hundred KiB.
    uint32_t RuntimeAlloc(uint32_t size, uint32_t align = 16);

private:
    struct Mapping {
        uint32_t guest_base = 0;
        uint32_t size = 0;
        void* backing = nullptr;
    };
    static constexpr int kMaxMappings = 16;

    uint8_t* base_ = nullptr;
    void* reservation_ = nullptr;
    Mapping mappings_[kMaxMappings]{};
    int mapping_count_ = 0;
    uint32_t runtime_cursor_ = memmap::kRuntime.base;
};

/// Shorthand used throughout the HLE code.
inline GuestMemory& Mem() { return GuestMemory::Get(); }

} // namespace splatnx::os
