// SPDX-License-Identifier: MIT
// Shim for Cemu's performance monitor: timing hooks become no-ops.
#pragma once
struct LattePerfStatTimer {
    void beginMeasuring() {}
    void endMeasuring() {}
};
struct LattePerformanceMonitor_t {
    LattePerfStatTimer gpuTime_shaderCreate;
};
inline LattePerformanceMonitor_t performanceMonitor;
