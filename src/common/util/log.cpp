#include "common/util/log.h"

#include <windows.h>

#include <share.h>

#include <cstdarg>
#include <cstdio>
#include <atomic>
#include <mutex>

#include "common/util/paths.h"

namespace fmvr::log {
namespace {

std::mutex g_mutex;
FILE* g_file = nullptr;
bool g_console = false;
Level g_minLevel = Level::Info;
LARGE_INTEGER g_frequency{};
LARGE_INTEGER g_start{};
// The log stops at this size with one closing line: a runaway logger then
// costs the frame rate nothing more than a check.
constexpr long long kMaxLogBytes = 100ll * 1024 * 1024;
long long g_logBytes = 0;
std::atomic<bool> g_full{false};
std::atomic<bool> g_open{false};  // a log file is open: nothing is formatted otherwise

const char* LevelTag(Level level) {
    switch (level) {
        case Level::Trace: return "trace";
        case Level::Info:  return "info ";
        case Level::Warn:  return "WARN ";
        case Level::Error: return "ERROR";
        default:           return "?????";
    }
}

double SecondsSinceStart() {
    LARGE_INTEGER now{};
    ::QueryPerformanceCounter(&now);
    if (g_frequency.QuadPart == 0) {
        return 0.0;
    }
    return static_cast<double>(now.QuadPart - g_start.QuadPart) /
           static_cast<double>(g_frequency.QuadPart);
}

}  // namespace

void Init(bool allocateConsole) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_file != nullptr) {
        return;
    }

    ::QueryPerformanceFrequency(&g_frequency);
    ::QueryPerformanceCounter(&g_start);

    // Not _wfopen_s: the secure variants open with *exclusive* access, which
    // locks the log for the whole session and makes it unreadable while the
    // game is running -- precisely when you want to tail it. _SH_DENYWR keeps
    // other writers out but lets readers in.
    const std::wstring path = ModuleFile(L"forzavr.log");
    g_file = ::_wfsopen(path.c_str(), L"w", _SH_DENYWR);

    if (allocateConsole && !g_console) {
        if (::AllocConsole()) {
            ::SetConsoleTitleW(L"ForzaMotorsportVR");
            FILE* dummy = nullptr;
            ::freopen_s(&dummy, "CONOUT$", "w", stdout);
            g_console = true;
        }
    }

    g_open.store(g_file != nullptr || g_console);
    if (g_file != nullptr) {
        std::fprintf(g_file, "ForzaMotorsportVR log -- host process %ls\n",
                     ProcessName().c_str());
        std::fflush(g_file);
    }
}

void Shutdown() {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_open.store(false);
    if (g_file != nullptr) {
        std::fflush(g_file);
        std::fclose(g_file);
        g_file = nullptr;
    }
    if (g_console) {
        ::FreeConsole();
        g_console = false;
    }
}

void SetMinLevel(Level level) {
    g_minLevel = level;
}

Level ParseLevel(const std::string& text, Level fallback) {
    if (text == "trace") return Level::Trace;
    if (text == "info")  return Level::Info;
    if (text == "warn")  return Level::Warn;
    if (text == "error") return Level::Error;
    if (text == "off")   return Level::Off;
    return fallback;
}

void Writef(Level level, const char* format, ...) {
    if (level < g_minLevel || g_full.load(std::memory_order_relaxed) ||
        !g_open.load(std::memory_order_relaxed)) {
        return;
    }

    char message[1024];
    va_list args;
    va_start(args, format);
    ::_vsnprintf_s(message, sizeof(message), _TRUNCATE, format, args);
    va_end(args);

    char line[1200];
    const int written = ::_snprintf_s(line, sizeof(line), _TRUNCATE,
                                      "[%9.3f] [%s] %s\n",
                                      SecondsSinceStart(), LevelTag(level),
                                      message);
    if (written <= 0) {
        return;
    }

    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_file != nullptr && g_logBytes >= kMaxLogBytes) {
        return;
    }
    if (g_file != nullptr) {
        g_logBytes += written;
        if (g_logBytes >= kMaxLogBytes) {
            std::fputs("[log] 100 MB reached: nothing more is logged this session\n", g_file);
            std::fflush(g_file);
            g_full.store(true, std::memory_order_relaxed);
            return;
        }
        std::fputs(line, g_file);
        // Flushed every line on purpose: when the game hard-crashes, the tail
        // of the log is the only evidence of what we were doing.
        std::fflush(g_file);
    }
    if (g_console) {
        std::fputs(line, stdout);
        std::fflush(stdout);
    }
    // Only under a debugger: without one, OutputDebugString hands the text
    // to any DBWIN listener and waits up to 10 s per line when that listener
    // has stopped reading (2026-12-11: every log line stalled the game 10 s).
    if (::IsDebuggerPresent()) {
        ::OutputDebugStringA(line);
    }
}

std::string FormatHresult(long hr) {
    char* text = nullptr;
    const DWORD length = ::FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
            FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, static_cast<DWORD>(hr),
        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<char*>(&text), 0, nullptr);

    char buffer[256];
    if (length != 0 && text != nullptr) {
        // Trim the trailing CRLF FormatMessage insists on.
        std::string description(text, length);
        while (!description.empty() &&
               (description.back() == '\r' || description.back() == '\n')) {
            description.pop_back();
        }
        ::_snprintf_s(buffer, sizeof(buffer), _TRUNCATE, "0x%08lX (%s)",
                      static_cast<unsigned long>(hr), description.c_str());
    } else {
        ::_snprintf_s(buffer, sizeof(buffer), _TRUNCATE, "0x%08lX",
                      static_cast<unsigned long>(hr));
    }
    if (text != nullptr) {
        ::LocalFree(text);
    }
    return buffer;
}

}  // namespace fmvr::log
