#include "common/dev_watch.h"

#include <windows.h>

#include <tlhelp32.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>

#include "common/util/log.h"
#include "common/util/paths.h"

namespace fmvr::dev {
namespace {

constexpr int kMaxSites = 256;
constexpr int kStackQwords = 512;
constexpr DWORD64 kResumeFlag = 0x10000;  // EFLAGS.RF: step over an execute breakpoint once

enum class Mode { Write, Access, Exec };

struct Site {
    DWORD64 rip = 0;
    unsigned long long count = 0;
    CONTEXT first{};
    DWORD64 stack[kStackQwords]{};
    int stackCount = 0;
};

Site g_sites[kMaxSites];
int g_siteCount = 0;
std::atomic_flag g_sitesLock = ATOMIC_FLAG_INIT;

std::atomic<bool> g_armed{false};
std::atomic<bool> g_busy{false};
Mode g_mode = Mode::Write;
DWORD64 g_address = 0;
int g_length = 4;
DWORD g_durationMs = 0;
int g_whenRegister = -1;  // index into kRegisters, or -1
DWORD64 g_whenValue = 0;
std::atomic<unsigned long long> g_filtered{0};
PVOID g_handler = nullptr;

struct RegisterName {
    const char* name;
    DWORD64 CONTEXT::*member;
};
const RegisterName kRegisters[] = {
    {"rax", &CONTEXT::Rax}, {"rcx", &CONTEXT::Rcx}, {"rdx", &CONTEXT::Rdx}, {"rbx", &CONTEXT::Rbx},
    {"rsp", &CONTEXT::Rsp}, {"rbp", &CONTEXT::Rbp}, {"rsi", &CONTEXT::Rsi}, {"rdi", &CONTEXT::Rdi},
    {"r8", &CONTEXT::R8},   {"r9", &CONTEXT::R9},   {"r10", &CONTEXT::R10}, {"r11", &CONTEXT::R11},
    {"r12", &CONTEXT::R12}, {"r13", &CONTEXT::R13}, {"r14", &CONTEXT::R14}, {"r15", &CONTEXT::R15},
};

DWORD64 Dr7For(Mode mode, int length) {
    const DWORD64 rw = mode == Mode::Exec ? 0 : (mode == Mode::Write ? 1 : 3);
    DWORD64 len = 0;
    if (mode != Mode::Exec) {
        len = length == 1 ? 0 : length == 2 ? 1 : length == 8 ? 2 : 3;
    }
    return 0x1 | (rw << 16) | (len << 18);
}

// Runs on whichever game thread tripped the breakpoint. No allocation, no
// logging, no locks other than the spin flag.
LONG CALLBACK Handler(EXCEPTION_POINTERS* info) {
    if (info->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    CONTEXT* context = info->ContextRecord;
    if ((context->Dr6 & 0x1) == 0) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    context->Dr6 = 0;
    if (!g_armed.load(std::memory_order_acquire)) {
        // A thread that was missed by the disarm pass: clean it up here.
        context->Dr7 = 0;
        context->Dr0 = 0;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (g_mode == Mode::Exec) {
        context->EFlags |= kResumeFlag;
    }
    if (g_whenRegister >= 0 && context->*(kRegisters[g_whenRegister].member) != g_whenValue) {
        g_filtered.fetch_add(1, std::memory_order_relaxed);
        return EXCEPTION_CONTINUE_EXECUTION;
    }

    while (g_sitesLock.test_and_set(std::memory_order_acquire)) {
        ::YieldProcessor();
    }
    Site* site = nullptr;
    for (int i = 0; i < g_siteCount; ++i) {
        if (g_sites[i].rip == context->Rip) {
            site = &g_sites[i];
            break;
        }
    }
    if (site == nullptr && g_siteCount < kMaxSites) {
        site = &g_sites[g_siteCount++];
        site->rip = context->Rip;
        site->count = 0;
        site->first = *context;
        // The stack above RSP, as far as it is committed: return addresses
        // in there name the callers.
        MEMORY_BASIC_INFORMATION region{};
        site->stackCount = 0;
        if (::VirtualQuery(reinterpret_cast<void*>(context->Rsp), &region, sizeof(region)) != 0) {
            const DWORD64 end = reinterpret_cast<DWORD64>(region.BaseAddress) + region.RegionSize;
            const DWORD64 available = (end - context->Rsp) / sizeof(DWORD64);
            site->stackCount = static_cast<int>(available < kStackQwords ? available : kStackQwords);
            std::memcpy(site->stack, reinterpret_cast<void*>(context->Rsp),
                        static_cast<size_t>(site->stackCount) * sizeof(DWORD64));
        }
    }
    if (site != nullptr) {
        ++site->count;
    }
    g_sitesLock.clear(std::memory_order_release);
    return EXCEPTION_CONTINUE_EXECUTION;
}

// Programs DR0/DR7 on every other thread of the process. Nothing between a
// SuspendThread and its ResumeThread may allocate or log: the suspended
// thread may hold the heap or the log lock.
int ProgramThreads(DWORD64 address, DWORD64 dr7) {
    const DWORD self = ::GetCurrentThreadId();
    const DWORD pid = ::GetCurrentProcessId();
    const HANDLE snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return 0;
    }
    int programmed = 0;
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL ok = ::Thread32First(snapshot, &entry); ok; ok = ::Thread32Next(snapshot, &entry)) {
        if (entry.th32OwnerProcessID != pid || entry.th32ThreadID == self) {
            continue;
        }
        const HANDLE thread = ::OpenThread(
            THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE,
            entry.th32ThreadID);
        if (thread == nullptr) {
            continue;
        }
        if (::SuspendThread(thread) != static_cast<DWORD>(-1)) {
            CONTEXT context{};
            context.ContextFlags = CONTEXT_DEBUG_REGISTERS;
            if (::GetThreadContext(thread, &context)) {
                context.Dr0 = address;
                context.Dr6 = 0;
                context.Dr7 = dr7;
                if (::SetThreadContext(thread, &context)) {
                    ++programmed;
                }
            }
            ::ResumeThread(thread);
        }
        ::CloseHandle(thread);
    }
    ::CloseHandle(snapshot);
    return programmed;
}

void WriteAddress(FILE* out, DWORD64 address, DWORD64 base, DWORD64 size) {
    if (address >= base && address < base + size) {
        std::fprintf(out, "+0x%llX", address - base);
    } else {
        std::fprintf(out, "0x%llX", address);
    }
}

void DumpResults() {
    const HMODULE exe = ::GetModuleHandleW(nullptr);
    const auto base = reinterpret_cast<DWORD64>(exe);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(exe);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(
        reinterpret_cast<const BYTE*>(exe) + dos->e_lfanew);
    const DWORD64 size = nt->OptionalHeader.SizeOfImage;

    const std::wstring path = ModuleFile(L"vrmod_watch.tmp");
    FILE* out = nullptr;
    if (::_wfopen_s(&out, path.c_str(), L"w") != 0 || out == nullptr) {
        GVR_ERROR("dev watch: cannot write results");
        return;
    }
    unsigned long long total = 0;
    for (int i = 0; i < g_siteCount; ++i) {
        total += g_sites[i].count;
    }
    std::fprintf(out, "%d distinct instruction(s), %llu hit(s), %llu filtered out, address ",
                 g_siteCount, total, g_filtered.load());
    WriteAddress(out, g_address, base, size);
    std::fprintf(out, "\n");
    for (int i = 0; i < g_siteCount; ++i) {
        const Site& site = g_sites[i];
        std::fprintf(out, "%s ", g_mode == Mode::Exec ? "at" : "after");
        WriteAddress(out, site.rip, base, size);
        std::fprintf(out, " x%llu\n   ", site.count);
        for (const RegisterName& reg : kRegisters) {
            std::fprintf(out, " %s=", reg.name);
            WriteAddress(out, site.first.*(reg.member), base, size);
        }
        std::fprintf(out, "\n    stack code:");
        for (int k = 0; k < site.stackCount; ++k) {
            if (site.stack[k] >= base && site.stack[k] < base + size) {
                std::fprintf(out, " +0x%llX", site.stack[k] - base);
            }
        }
        std::fprintf(out, "\n");
    }
    std::fclose(out);
    // Renamed into place so the reader never sees a half-written file.
    const std::wstring finalPath = ModuleFile(L"vrmod_watch.out");
    ::MoveFileExW(path.c_str(), finalPath.c_str(), MOVEFILE_REPLACE_EXISTING);
    GVR_INFO("dev watch: done, %d site(s), %llu hit(s)", g_siteCount, total);
}

DWORD WINAPI WatchThread(LPVOID) {
    if (g_handler == nullptr) {
        g_handler = ::AddVectoredExceptionHandler(1, &Handler);
    }
    g_siteCount = 0;
    g_filtered.store(0);
    g_armed.store(true, std::memory_order_release);
    const int armed = ProgramThreads(g_address, Dr7For(g_mode, g_length));
    GVR_INFO("dev watch: armed %d thread(s) on %p for %lu ms", armed,
             reinterpret_cast<void*>(g_address), g_durationMs);
    ::Sleep(g_durationMs);
    g_armed.store(false, std::memory_order_release);
    ProgramThreads(0, 0);
    ::Sleep(50);  // let handlers already running finish
    DumpResults();
    g_busy.store(false, std::memory_order_release);
    return 0;
}

bool ParseCommand(const char* text) {
    char mode[16] = {};
    char when[64] = {};
    unsigned long long address = 0;
    int length = 4;
    unsigned long duration = 0;
    const int fields =
        ::sscanf_s(text, "%15s %llx %d %lu %63s", mode, static_cast<unsigned>(sizeof(mode)),
                   &address, &length, &duration, when, static_cast<unsigned>(sizeof(when)));
    if (fields < 4 || address == 0 || duration == 0 || duration > 60000) {
        return false;
    }
    if (std::strcmp(mode, "write") == 0) {
        g_mode = Mode::Write;
    } else if (std::strcmp(mode, "access") == 0) {
        g_mode = Mode::Access;
    } else if (std::strcmp(mode, "exec") == 0) {
        g_mode = Mode::Exec;
    } else {
        return false;
    }
    if (length != 1 && length != 2 && length != 4 && length != 8) {
        return false;
    }
    g_whenRegister = -1;
    if (fields == 5) {
        char* equals = std::strchr(when, '=');
        if (equals == nullptr) {
            return false;
        }
        *equals = '\0';
        for (int i = 0; i < static_cast<int>(ARRAYSIZE(kRegisters)); ++i) {
            if (std::strcmp(when, kRegisters[i].name) == 0) {
                g_whenRegister = i;
            }
        }
        if (g_whenRegister < 0) {
            return false;
        }
        g_whenValue = ::_strtoui64(equals + 1, nullptr, 16);
    }
    g_address = address;
    g_length = length;
    g_durationMs = duration;
    return true;
}

}  // namespace

void PollWatchCommand() {
    static unsigned calls = 0;
    if (++calls % 30 != 0 || g_busy.load(std::memory_order_acquire)) {
        return;
    }
    const std::wstring path = ModuleFile(L"vrmod_watch.cmd");
    if (::GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        return;
    }
    char text[256] = {};
    FILE* file = nullptr;
    if (::_wfopen_s(&file, path.c_str(), L"r") == 0 && file != nullptr) {
        std::fgets(text, sizeof(text), file);
        std::fclose(file);
    }
    ::DeleteFileW(path.c_str());
    if (!ParseCommand(text)) {
        GVR_WARN("dev watch: bad command '%s'", text);
        return;
    }
    GVR_INFO("dev watch: command '%s'", text);
    g_busy.store(true, std::memory_order_release);
    const HANDLE thread = ::CreateThread(nullptr, 0, &WatchThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        ::CloseHandle(thread);
    } else {
        g_busy.store(false, std::memory_order_release);
    }
}

}  // namespace fmvr::dev
