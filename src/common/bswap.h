// SPDX-License-Identifier: MIT
// Byte-order helpers.
//
// The Wii U's Espresso (PowerPC 750 derivative) is big-endian; the Switch's
// Cortex-A57 runs little-endian. Every multi-byte value that crosses the
// guest/host boundary has to be swapped exactly once:
//
//   * Guest memory stays big-endian at all times. Recompiled code reads it
//     through mem_read_*/mem_write_* (which swap), and host HLE code reads it
//     through the `be<T>` wrapper below.
//   * File formats from the dump (RPX, SARC, Yaz0, BFRES, ...) are big-endian
//     and are parsed with load_be<T>() / be<T> views, never with raw casts.
//   * GPU data (vertex/index/uniform buffers) is big-endian in guest memory and
//     must be swapped before Maxwell sees it — see docs/architecture.md.
#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace splatnx {

namespace detail {
template <typename T, bool = std::is_enum_v<T>>
struct integral_of { using type = T; };
template <typename T>
struct integral_of<T, true> { using type = std::underlying_type_t<T>; };
} // namespace detail

template <typename T>
[[nodiscard]] constexpr T byteswap(T v) noexcept {
    static_assert(std::is_trivially_copyable_v<T>);
    if constexpr (sizeof(T) == 1) {
        return v;
    } else if constexpr (std::is_integral_v<T> || std::is_enum_v<T>) {
        using U = std::make_unsigned_t<typename detail::integral_of<T>::type>;
        U u = static_cast<U>(v);
        if constexpr (sizeof(T) == 2) u = __builtin_bswap16(u);
        else if constexpr (sizeof(T) == 4) u = __builtin_bswap32(u);
        else if constexpr (sizeof(T) == 8) u = __builtin_bswap64(u);
        return static_cast<T>(u);
    } else if constexpr (std::is_same_v<T, float>) {
        return std::bit_cast<float>(__builtin_bswap32(std::bit_cast<uint32_t>(v)));
    } else if constexpr (std::is_same_v<T, double>) {
        return std::bit_cast<double>(__builtin_bswap64(std::bit_cast<uint64_t>(v)));
    } else {
        static_assert(sizeof(T) == 0, "byteswap: unsupported type");
    }
}

template <typename T>
[[nodiscard]] constexpr T from_be(T v) noexcept {
    if constexpr (std::endian::native == std::endian::big) return v;
    else return byteswap(v);
}

template <typename T>
[[nodiscard]] constexpr T to_be(T v) noexcept { return from_be(v); }

/// Unaligned big-endian load from a byte buffer (file parsing).
template <typename T>
[[nodiscard]] inline T load_be(const void* p) noexcept {
    T v;
    std::memcpy(&v, p, sizeof(T));
    return from_be(v);
}

template <typename T>
inline void store_be(void* p, T v) noexcept {
    v = to_be(v);
    std::memcpy(p, &v, sizeof(T));
}

/// Unaligned little-endian load (ZArchive footer is BE, but some Switch-side
/// caches we write are LE; keep both explicit).
template <typename T>
[[nodiscard]] inline T load_le(const void* p) noexcept {
    T v;
    std::memcpy(&v, p, sizeof(T));
    if constexpr (std::endian::native == std::endian::big) v = byteswap(v);
    return v;
}

/// A value stored big-endian in memory. Use it for every field of a structure
/// that lives in guest memory or in a big-endian file, e.g.
///
///     struct OSThreadGuest { be<uint32_t> tag; be<int32_t> priority; ... };
///
/// sizeof(be<T>) == sizeof(T) and it is trivially copyable, so a pointer into
/// guest memory can be reinterpreted as `const GuestStruct*` safely as long as
/// the guest address satisfies alignof(T) (guest ABI guarantees natural
/// alignment for these structures).
template <typename T>
class be {
public:
    static_assert(std::is_trivially_copyable_v<T>);

    constexpr be() noexcept = default;
    constexpr be(T v) noexcept : raw_(to_be(v)) {}   // NOLINT(implicit)

    [[nodiscard]] constexpr T value() const noexcept { return from_be(raw_); }
    constexpr operator T() const noexcept { return value(); }  // NOLINT(implicit)

    constexpr be& operator=(T v) noexcept { raw_ = to_be(v); return *this; }
    constexpr be& operator+=(T v) noexcept { return *this = value() + v; }
    constexpr be& operator-=(T v) noexcept { return *this = value() - v; }
    constexpr be& operator|=(T v) noexcept { return *this = value() | v; }
    constexpr be& operator&=(T v) noexcept { return *this = value() & v; }

    /// Raw storage access (already big-endian) — for memcpy-style bulk paths.
    [[nodiscard]] constexpr T raw() const noexcept { return raw_; }

private:
    T raw_{};
};

static_assert(sizeof(be<uint32_t>) == 4 && std::is_trivially_copyable_v<be<uint32_t>>);
static_assert(byteswap<uint32_t>(0x11223344u) == 0x44332211u);
static_assert(byteswap<uint16_t>(0xAABBu) == 0xBBAAu);

/// Swap a run of 32-bit words in place (uniform blocks, most vertex data).
inline void swap32_inplace(void* data, size_t count) noexcept {
    auto* p = static_cast<uint32_t*>(data);
    for (size_t i = 0; i < count; ++i) p[i] = __builtin_bswap32(p[i]);
}

/// Copy-and-swap 32-bit words (dst/src must not overlap). The compiler turns
/// this into REV32 over NEON registers at -O2 on AArch64.
inline void copy_swap32(void* dst, const void* src, size_t count) noexcept {
    auto* d = static_cast<uint32_t*>(dst);
    auto* s = static_cast<const uint32_t*>(src);
    for (size_t i = 0; i < count; ++i) d[i] = __builtin_bswap32(s[i]);
}

inline void copy_swap16(void* dst, const void* src, size_t count) noexcept {
    auto* d = static_cast<uint16_t*>(dst);
    auto* s = static_cast<const uint16_t*>(src);
    for (size_t i = 0; i < count; ++i) d[i] = __builtin_bswap16(s[i]);
}

} // namespace splatnx
