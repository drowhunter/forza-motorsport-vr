#include "common/crash_log.h"

#include <windows.h>

#include <atomic>

#include "common/util/log.h"

namespace fmvr::crashlog {
namespace {

std::atomic<int> g_budget{24};
PVOID g_handler = nullptr;

bool Serious(DWORD code) {
    switch (code) {
        case EXCEPTION_ACCESS_VIOLATION:
        case EXCEPTION_ILLEGAL_INSTRUCTION:
        case EXCEPTION_PRIV_INSTRUCTION:
        case EXCEPTION_STACK_OVERFLOW:
        case EXCEPTION_INT_DIVIDE_BY_ZERO:
        case EXCEPTION_IN_PAGE_ERROR:
        case STATUS_HEAP_CORRUPTION:
        case STATUS_STACK_BUFFER_OVERRUN:  // also __fastfail
        case 0xC0000420:                   // assertion failure
        case 0xC000041D:                   // fatal user callback exception
            return true;
        default:
            return false;
    }
}

void Describe(const void* address, char* out, size_t size) {
    HMODULE module = nullptr;
    if (::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                 GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                             static_cast<LPCWSTR>(address), &module) &&
        module != nullptr) {
        char path[MAX_PATH] = {};
        ::GetModuleFileNameA(module, path, MAX_PATH);
        const char* name = path;
        for (const char* p = path; *p; ++p) {
            if (*p == '\\' || *p == '/') name = p + 1;
        }
        _snprintf_s(out, size, _TRUNCATE, "%s+0x%llX", name,
                    static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(address) -
                                                    reinterpret_cast<uintptr_t>(module)));
    } else {
        _snprintf_s(out, size, _TRUNCATE, "%p", address);
    }
}

LONG CALLBACK Handler(EXCEPTION_POINTERS* info) {
    const EXCEPTION_RECORD* record = info->ExceptionRecord;
    if (!Serious(record->ExceptionCode) || g_budget.fetch_sub(1) <= 0) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    char where[160];
    Describe(record->ExceptionAddress, where, sizeof(where));
    char caller[160];
    const auto* rsp = reinterpret_cast<const void* const*>(info->ContextRecord->Rsp);
    const void* returnAddress = nullptr;
    __try {
        returnAddress = rsp[0];
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    Describe(returnAddress, caller, sizeof(caller));
    GVR_ERROR("exception 0x%08lX at %s (thread %lu), [rsp] %s, info %llX %llX",
              record->ExceptionCode, where, ::GetCurrentThreadId(), caller,
              record->NumberParameters > 0 ? record->ExceptionInformation[0] : 0ull,
              record->NumberParameters > 1 ? record->ExceptionInformation[1] : 0ull);
    // Back-trace a few frames by return addresses that land in code.
    void* frames[16];
    const USHORT count = ::RtlCaptureStackBackTrace(0, 16, frames, nullptr);
    for (USHORT i = 0; i < count; ++i) {
        char frame[160];
        Describe(frames[i], frame, sizeof(frame));
        GVR_ERROR("  handler frame %u: %s", i, frame);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

}  // namespace

void Install() {
    if (g_handler == nullptr) {
        g_handler = ::AddVectoredExceptionHandler(0, &Handler);
    }
}

void NoteProcessDetach(bool processTerminating) {
    GVR_INFO("process detach (%s)", processTerminating ? "process is terminating"
                                                       : "FreeLibrary / normal unload");
}

}  // namespace fmvr::crashlog
