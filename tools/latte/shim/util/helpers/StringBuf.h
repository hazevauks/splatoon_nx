// SPDX-License-Identifier: MIT
// Shim for Cemu's StringBuf: the growable text buffer the GLSL emitter
// writes into (add / addFmt / c_str / getLen / reset / shrink_to_fit).
#pragma once

#include <format>
#include <string>
#include <string_view>

class StringBuf {
public:
    explicit StringBuf(uint32 reserve) { s_.reserve(reserve); }

    void add(const char* text) { s_.append(text); }
    void add(std::string_view text) { s_.append(text); }

    template <typename... Args>
    void addFmt(std::format_string<Args...> f, Args&&... args) {
        std::format_to(std::back_inserter(s_), f, std::forward<Args>(args)...);
    }

    void reset() { s_.clear(); }
    [[nodiscard]] uint32 getLen() const { return uint32(s_.size()); }
    [[nodiscard]] const char* c_str() const { return s_.c_str(); }
    void shrink_to_fit() { s_.shrink_to_fit(); }

private:
    std::string s_;
};
