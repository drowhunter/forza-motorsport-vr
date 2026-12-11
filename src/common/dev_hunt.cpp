#include "common/dev_hunt.h"

#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <string>
#include <vector>

#include "common/util/log.h"
#include "common/util/paths.h"
#include "common/rtti.h"
#include "vr12_settings.h"

namespace fmvr::dev {
namespace {

constexpr size_t kMaxCandidates = 4'000'000;

std::vector<uintptr_t> g_candidates;
std::atomic<bool> g_busy{false};

std::wstring HuntFile(const wchar_t* name) {
    return ModuleFile(name);
}

FILE* OpenOut() {
    FILE* out = nullptr;
    _wfopen_s(&out, HuntFile(L"fmvr_hunt.out").c_str(), L"a");
    return out;
}

bool Writable(DWORD protect) {
    if (protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
    const DWORD base = protect & 0xFF;
    return base == PAGE_READWRITE || base == PAGE_WRITECOPY || base == PAGE_EXECUTE_READWRITE ||
           base == PAGE_EXECUTE_WRITECOPY;
}

// Copies one region in chunks; a chunk that faults is skipped.
bool SafeCopy(void* destination, const void* source, size_t size) {
    __try {
        std::memcpy(destination, source, size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SafeRead(uintptr_t address, float* value) {
    return SafeCopy(value, reinterpret_cast<const void*>(address), sizeof(float));
}

bool SafeWrite(uintptr_t address, float value) {
    __try {
        *reinterpret_cast<volatile float*>(address) = value;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool Near(float a, float b, float tolerance) {
    return std::isfinite(a) && std::fabs(a - b) <= tolerance;
}

void Scan(float value, float tolerance, FILE* out) {
    g_candidates.clear();
    const HMODULE self = [] {
        HMODULE module = nullptr;
        ::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                 GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                             reinterpret_cast<LPCWSTR>(&Scan), &module);
        return module;
    }();
    std::vector<float> chunk(1 << 16);
    uintptr_t address = 0x10000;
    size_t regions = 0;
    size_t bytes = 0;
    MEMORY_BASIC_INFORMATION info{};
    while (::VirtualQuery(reinterpret_cast<void*>(address), &info, sizeof(info)) == sizeof(info)) {
        const uintptr_t base = reinterpret_cast<uintptr_t>(info.BaseAddress);
        const uintptr_t end = base + info.RegionSize;
        if (end <= address) break;
        if (info.State == MEM_COMMIT && Writable(info.Protect) &&
            info.AllocationBase != self) {
            ++regions;
            for (uintptr_t at = base; at < end; at += chunk.size() * sizeof(float)) {
                const size_t size = (std::min)(chunk.size() * sizeof(float),
                                               static_cast<size_t>(end - at));
                if (!SafeCopy(chunk.data(), reinterpret_cast<const void*>(at), size)) continue;
                bytes += size;
                for (size_t i = 0; i < size / sizeof(float); ++i) {
                    if (Near(chunk[i], value, tolerance)) {
                        if (g_candidates.size() < kMaxCandidates) {
                            g_candidates.push_back(at + i * sizeof(float));
                        }
                    }
                }
            }
        }
        address = end;
    }
    std::fprintf(out, "scan %g +-%g: %zu candidates in %zu regions, %zu MB\n", value, tolerance,
                 g_candidates.size(), regions, bytes >> 20);
}

void Next(float value, float tolerance, FILE* out) {
    std::vector<uintptr_t> kept;
    for (const uintptr_t address : g_candidates) {
        float now = 0.0f;
        if (SafeRead(address, &now) && Near(now, value, tolerance)) kept.push_back(address);
    }
    std::fprintf(out, "next %g +-%g: %zu -> %zu candidates\n", value, tolerance,
                 g_candidates.size(), kept.size());
    g_candidates.swap(kept);
}

void List(size_t count, FILE* out) {
    const HMODULE game = ::GetModuleHandleW(nullptr);
    const uintptr_t gameBase = reinterpret_cast<uintptr_t>(game);
    for (size_t i = 0; i < g_candidates.size() && i < count; ++i) {
        const uintptr_t address = g_candidates[i];
        MEMORY_BASIC_INFORMATION info{};
        ::VirtualQuery(reinterpret_cast<void*>(address), &info, sizeof(info));
        const bool inGame = info.AllocationBase == game;
        std::fprintf(out, "[%zu] %p %s", i, reinterpret_cast<void*>(address),
                     inGame ? "exe" : (info.Type == MEM_IMAGE ? "image" : "heap"));
        if (inGame) std::fprintf(out, " +0x%llX", static_cast<unsigned long long>(address - gameBase));
        std::fprintf(out, " |");
        for (int k = -4; k <= 4; ++k) {
            float v = 0.0f;
            if (SafeRead(address + k * 4, &v)) std::fprintf(out, k == 0 ? " [%g]" : " %g", v);
        }
        std::fprintf(out, "\n");
    }
}

void Poke(float value, int milliseconds, size_t first, size_t last, FILE* out) {
    if (g_candidates.empty() || first >= g_candidates.size()) {
        std::fprintf(out, "poke: nothing in range\n");
        return;
    }
    last = (std::min)(last, g_candidates.size() - 1);
    std::vector<float> saved;
    for (size_t i = first; i <= last; ++i) {
        float v = 0.0f;
        SafeRead(g_candidates[i], &v);
        saved.push_back(v);
    }
    const ULONGLONG until = ::GetTickCount64() + milliseconds;
    size_t passes = 0;
    while (::GetTickCount64() < until) {
        for (size_t i = first; i <= last; ++i) SafeWrite(g_candidates[i], value);
        ++passes;
        if ((passes & 63) == 0) ::Sleep(0);
    }
    for (size_t i = first; i <= last; ++i) SafeWrite(g_candidates[i], saved[i - first]);
    std::fprintf(out, "poke %g into [%zu..%zu] for %d ms (%zu passes), restored\n", value, first,
                 last, milliseconds, passes);
}

void Set(float value, size_t index, FILE* out) {
    if (index >= g_candidates.size()) return;
    float before = 0.0f;
    SafeRead(g_candidates[index], &before);
    SafeWrite(g_candidates[index], value);
    std::fprintf(out, "set [%zu] %g -> %g (not restored)\n", index, before, value);
}

// Samples a candidate for a while: does the game keep rewriting it?
void Watch(size_t index, int milliseconds, FILE* out) {
    if (index >= g_candidates.size()) return;
    float last = 0.0f;
    SafeRead(g_candidates[index], &last);
    std::fprintf(out, "watch [%zu] starts at %g\n", index, last);
    const ULONGLONG until = ::GetTickCount64() + milliseconds;
    int changes = 0;
    while (::GetTickCount64() < until) {
        float now = 0.0f;
        if (SafeRead(g_candidates[index], &now) && now != last) {
            if (++changes <= 20) std::fprintf(out, "  %llu: %g\n", ::GetTickCount64(), now);
            last = now;
        }
    }
    std::fprintf(out, "watch [%zu]: %d changes, ends at %g\n", index, changes, last);
}

// Polymorphic objects that start at most 0x1000 bytes before a candidate.
void Owner(size_t index, FILE* out) {
    if (index >= g_candidates.size()) return;
    const HMODULE game = ::GetModuleHandleW(nullptr);
    const uintptr_t address = g_candidates[index];
    for (uintptr_t at = address & ~uintptr_t{7}; at + 0x1000 > address; at -= 8) {
        if (const char* name = rtti::ClassNameOf(game, reinterpret_cast<const void*>(at))) {
            std::fprintf(out, "owner [%zu]: %p %s, candidate at +0x%llX\n", index,
                         reinterpret_cast<void*>(at), name,
                         static_cast<unsigned long long>(address - at));
        }
    }
}

DWORD WINAPI Worker(LPVOID parameter) {
    std::string* line = static_cast<std::string*>(parameter);
    char verb[16] = {};
    float a = 0.0f;
    float b = 0.0f;
    unsigned long long c = 0;
    unsigned long long d = 0;
    const int fields = sscanf_s(line->c_str(), "%15s %f %f %llu %llu", verb,
                                   static_cast<unsigned>(sizeof(verb)), &a, &b, &c, &d);
    if (FILE* out = OpenOut()) {
        const std::string command(verb);
        if (command == "scan" && fields >= 3) {
            Scan(a, b, out);
        } else if (command == "next" && fields >= 3) {
            Next(a, b, out);
        } else if (command == "list" && fields >= 2) {
            List(static_cast<size_t>(a), out);
        } else if (command == "poke" && fields >= 5) {
            Poke(a, static_cast<int>(b), static_cast<size_t>(c), static_cast<size_t>(d), out);
        } else if (command == "set" && fields >= 3) {
            Set(a, static_cast<size_t>(b), out);
        } else if (command == "watch" && fields >= 3) {
            Watch(static_cast<size_t>(a), static_cast<int>(b), out);
        } else if (command == "owner" && fields >= 2) {
            Owner(static_cast<size_t>(a), out);
        } else {
            std::fprintf(out, "unknown command: %s\n", line->c_str());
        }
        std::fprintf(out, "done\n");
        std::fclose(out);
    }
    delete line;
    g_busy.store(false);
    return 0;
}

}  // namespace

void PollHuntCommand() {
    static unsigned counter = 0;
    if (++counter % 30 != 0 || !vr12::GetSettings().devKeys.load() || g_busy.load()) return;
    const std::wstring path = HuntFile(L"fmvr_hunt.cmd");
    if (::GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return;
    FILE* in = nullptr;
    if (_wfopen_s(&in, path.c_str(), L"r") != 0 || in == nullptr) return;
    char buffer[256] = {};
    std::fgets(buffer, sizeof(buffer), in);
    std::fclose(in);
    ::DeleteFileW(path.c_str());
    g_busy.store(true);
    auto* line = new std::string(buffer);
    GVR_INFO("dev hunt: %s", buffer);
    if (HANDLE thread = ::CreateThread(nullptr, 0, &Worker, line, 0, nullptr)) {
        ::CloseHandle(thread);
    } else {
        delete line;
        g_busy.store(false);
    }
}

}  // namespace fmvr::dev
