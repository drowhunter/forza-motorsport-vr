#pragma once

#include <string>

namespace fmvr::log {

enum class Level { Trace = 0, Info = 1, Warn = 2, Error = 3, Off = 4 };

// Opens forzavr.log next to the DLL. Safe to call more than once.
void Init(bool allocateConsole);
void Shutdown();

void SetMinLevel(Level level);
Level ParseLevel(const std::string& text, Level fallback = Level::Info);

void Writef(Level level, const char* format, ...);

// Formats an HRESULT as "0x80070005 (Access is denied)".
std::string FormatHresult(long hr);

}  // namespace fmvr::log

#define GVR_TRACE(...) ::fmvr::log::Writef(::fmvr::log::Level::Trace, __VA_ARGS__)
#define GVR_INFO(...)  ::fmvr::log::Writef(::fmvr::log::Level::Info,  __VA_ARGS__)
#define GVR_WARN(...)  ::fmvr::log::Writef(::fmvr::log::Level::Warn,  __VA_ARGS__)
#define GVR_ERROR(...) ::fmvr::log::Writef(::fmvr::log::Level::Error, __VA_ARGS__)
