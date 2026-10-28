// SPDX-License-Identifier: MIT
// Stand-in for Cemu's precompiled header (Common/precompiled.h), force-
// included into the vendored decompiler (third_party/cemu_latte). Provides
// only what those files use: Cemu's integer names, asserts, logging, MPTR,
// enum-flag helpers, and C++20 replacements for the few fmt / boost
// facilities involved (no fmt or boost dependency on the host).
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <bitset>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

using uint64 = uint64_t;
using uint32 = uint32_t;
using uint16 = uint16_t;
using uint8 = uint8_t;
using sint64 = int64_t;
using sint32 = int32_t;
using sint16 = int16_t;
using sint8 = int8_t;
using MPTR = uint32_t;   // guest pointer
#define MPTR_NULL (0)

inline uint32 _swapEndianU32(uint32 v) { return __builtin_bswap32(v); }
inline uint16 _swapEndianU16(uint16 v) { return __builtin_bswap16(v); }

// --- asserts: debug checks are compiled out, hard ones abort --------------------
inline void cemu_assert(bool condition) {
    if (!condition) {
        std::fprintf(stderr, "cemu_assert failed\n");
        std::abort();
    }
}
inline void cemu_assert_debug(bool) {}
inline void cemu_assert_unimplemented() {}
inline void cemu_assert_suspicious() {}
inline void cemu_assert_error() { std::abort(); }
#define debug_printf(...) ((void)0)
inline void debugBreakpoint() {}
#define assert_dbg() ((void)0)
#define UNREACHABLE __builtin_unreachable()
#define FORCE_INLINE inline __attribute__((always_inline))

// --- fmt -> std::format ------------------------------------------------------------
namespace fmt {
using std::format;
using std::format_string;
template <typename... Args>
auto format_to_n(char* out, size_t n, std::format_string<Args...> f, Args&&... args) {
    return std::format_to_n(out, std::ptrdiff_t(n), f, std::forward<Args>(args)...);
}
} // namespace fmt

// fmt formats enums by their underlying value; std::format needs this.
template <typename T>
    requires std::is_enum_v<T>
struct std::formatter<T, char> : std::formatter<std::underlying_type_t<T>, char> {
    auto format(T v, std::format_context& ctx) const {
        return std::formatter<std::underlying_type_t<T>, char>::format(std::underlying_type_t<T>(v), ctx);
    }
};

// --- logging: to stderr, tagged ---------------------------------------------------------
enum class LogType { Force, APIErrors, Shader };
template <typename... Args>
void cemuLog_log(LogType, std::format_string<Args...> f, Args&&... args) {
    std::fprintf(stderr, "[cemu] %s\n", std::format(f, std::forward<Args>(args)...).c_str());
}
template <typename... Args>
void cemuLog_logDebug(LogType, std::format_string<Args...>, Args&&...) {}

// --- boost containers: plain vectors are good enough offline ------------------------
namespace boost::container {
template <typename T, size_t N>
using small_vector = std::vector<T>;
template <typename T, size_t N>
class static_vector : public std::vector<T> {
public:
    static_vector() { this->reserve(N); }
};
} // namespace boost::container

#define DEFINE_ENUM_FLAG_OPERATORS(T)                                                                     \
    inline T operator~(T a) { return (T) ~(std::underlying_type_t<T>)a; }                                 \
    inline T operator|(T a, T b) { return (T)((std::underlying_type_t<T>)a | (std::underlying_type_t<T>)b); } \
    inline T operator&(T a, T b) { return (T)((std::underlying_type_t<T>)a & (std::underlying_type_t<T>)b); } \
    inline T& operator|=(T& a, T b) { return a = a | b; }                                                  \
    inline T& operator&=(T& a, T b) { return a = a & b; }

template <typename T1, typename T2>
constexpr bool HAS_FLAG(T1 flags, T2 test_flag) { return (flags & (T1)test_flag) == (T1)test_flag; }

#include "Common/enumFlags.h"

// MSVC names AddrLib uses (Cemu's platform headers provide them elsewhere).
using DWORD = uint32_t;
inline unsigned char splatnx_BitScanReverse(DWORD* index, uint32_t mask) {
    if (!mask) return 0;
    *index = 31u - uint32_t(__builtin_clz(mask));
    return 1;
}
#define _BitScanReverse splatnx_BitScanReverse
