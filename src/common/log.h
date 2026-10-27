// SPDX-License-Identifier: MIT
// Minimal printf-style logger. On Switch the sink is redirected to a file on
// the SD card by the platform layer (stdout/stderr are not visible under
// hbloader unless nxlink is used).
#pragma once

#include <cstdarg>
#include <cstdio>

namespace splatnx::log {

enum class Level { Trace, Debug, Info, Warn, Error };

void SetSink(std::FILE* file);
void SetMinLevel(Level level);
/// Crash handler: stop taking the log mutex from now on.
void EnterEmergencyMode();
void Write(Level level, const char* tag, const char* fmt, ...) __attribute__((format(printf, 3, 4)));

} // namespace splatnx::log

#define SNX_TRACE(tag, ...) ::splatnx::log::Write(::splatnx::log::Level::Trace, tag, __VA_ARGS__)
#define SNX_DEBUG(tag, ...) ::splatnx::log::Write(::splatnx::log::Level::Debug, tag, __VA_ARGS__)
#define SNX_INFO(tag, ...)  ::splatnx::log::Write(::splatnx::log::Level::Info,  tag, __VA_ARGS__)
#define SNX_WARN(tag, ...)  ::splatnx::log::Write(::splatnx::log::Level::Warn,  tag, __VA_ARGS__)
#define SNX_ERROR(tag, ...) ::splatnx::log::Write(::splatnx::log::Level::Error, tag, __VA_ARGS__)
