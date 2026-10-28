// SPDX-License-Identifier: MIT
// Shim for Cemu util/helpers/helpers.h: only reverse_itr is used.
#pragma once

/// Range-for over a container in reverse.
template <typename T>
class reverse_itr {
public:
    explicit reverse_itr(T& iterable) : iterable_(iterable) {}
    auto begin() { return std::rbegin(iterable_); }
    auto end() { return std::rend(iterable_); }

private:
    T& iterable_;
};
