// SPDX-License-Identifier: MIT
#include "common/log.h"

#include <atomic>
#include <mutex>

namespace splatnx::log {
namespace {
std::FILE* g_sink = nullptr;
std::atomic<Level> g_min_level{Level::Info};
std::mutex g_mutex;

const char* LevelName(Level level) {
    switch (level) {
    case Level::Trace: return "T";
    case Level::Debug: return "D";
    case Level::Info:  return "I";
    case Level::Warn:  return "W";
    case Level::Error: return "E";
    }
    return "?";
}
} // namespace

void SetSink(std::FILE* file) {
    std::lock_guard lock(g_mutex);
    g_sink = file;
}

void SetMinLevel(Level level) { g_min_level = level; }

void Write(Level level, const char* tag, const char* fmt, ...) {
    if (level < g_min_level.load(std::memory_order_relaxed)) return;
    std::lock_guard lock(g_mutex);
    std::FILE* out = g_sink ? g_sink : stderr;
    std::fprintf(out, "[%s][%s] ", LevelName(level), tag);
    va_list args;
    va_start(args, fmt);
    std::vfprintf(out, fmt, args);
    va_end(args);
    std::fputc('\n', out);
    if (level >= Level::Warn) std::fflush(out);
}

} // namespace splatnx::log
