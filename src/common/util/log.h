#pragma once

#include <atomic>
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

// Counts calls for a limited log ("log the first N"): returns the count
// before this call, and stops counting at 1 << 20 so a hook that runs
// millions of times a second never wraps the counter back below the limit
// (a wrapped counter logged every call: 5 fps and a 9 GB log after ~25 min).
template <typename T>
inline T CountCall(std::atomic<T>& counter) {
    const T seen = counter.load(std::memory_order_relaxed);
    if (seen >= static_cast<T>(1 << 20)) return seen;
    return counter.fetch_add(1, std::memory_order_relaxed);
}

}  // namespace fmvr::log

#define GVR_TRACE(...) ::fmvr::log::Writef(::fmvr::log::Level::Trace, __VA_ARGS__)
#define GVR_INFO(...)  ::fmvr::log::Writef(::fmvr::log::Level::Info,  __VA_ARGS__)
#define GVR_WARN(...)  ::fmvr::log::Writef(::fmvr::log::Level::Warn,  __VA_ARGS__)
#define GVR_ERROR(...) ::fmvr::log::Writef(::fmvr::log::Level::Error, __VA_ARGS__)
