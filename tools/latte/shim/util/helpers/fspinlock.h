// SPDX-License-Identifier: MIT
// Shim for Cemu's FSpinlock.
#pragma once
class FSpinlock {
public:
    void lock() { m_.lock(); }
    void unlock() { m_.unlock(); }

private:
    std::mutex m_;
};
