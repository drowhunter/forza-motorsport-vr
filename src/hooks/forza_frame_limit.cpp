// Forza's limiter is a virtual function of the class Frame11: it picks a
// frame-rate mode, stores it in the object, and waits until 1/rate has passed
// since the start time in a timer inside the object; then it restarts the
// timer. Even "Unlocked" is a limit (1.1 x the recent rate, at least 60).
//
// The wait runs before the head tracker's own (xrWaitFrame), and a limit that
// is not a divisor of the headset's rate drops frames for good. The timer
// object holds a pointer to the function it reads the time with. Ours waits
// until 5 ms have passed since the start, then moves the start back a second:
// the limiter finds its own, longer time over. The mode stays the game's.
//
// A shorter limit rather than none: with none the frame thread runs about nine
// passes per shown frame, and the game hung while a track loaded.
//
// Data only, on purpose: the game exits after about 30 s when Frame11's vtable
// is changed, even by a detour that only passes on (measured 2026-12-22).
//
// The object hangs off the game's application object (CForza, at +0x68), which
// a static pointer of the exe leads to; both are recognised by their RTTI
// vtables. The two field offsets come from the limiter's own bytes. If
// a game update changes any of it the limiter is left alone.

#include "hooks/forza_frame_limit.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <vector>

#include "common/rtti.h"
#include "common/util/log.h"
#include "openxr/xr_head_tracker.h"
#include "vr12_settings.h"

namespace fmvr::forza {
namespace {

// The Frame11 object, set last: the present thread may use the rest then.
std::atomic<unsigned char*> g_frame{nullptr};
uint32_t g_modeOffset = 0;
uint32_t g_timerOffset = 0;
uint32_t g_clockOffset = 0;

using ClockFn = double(__fastcall*)(void* timer);
ClockFn g_clock = nullptr;
std::atomic<bool> g_skip{false};
// 200 passes a second: above any headset's rate, and not much more than the
// game's own when it is unlocked.
constexpr double kShortestPass = 0.005;

// The timer's first field is its start time. The limiter reads the time (first
// to compute its wait, then until the time is over) and subtracts the start
// after this returns; its restart reads the time once more and stores it.
double __fastcall ClockDetour(void* timer) {
    double time = g_clock(timer);
    if (!g_skip.load(std::memory_order_relaxed)) return time;
    auto* start = static_cast<double*>(timer);
    const double passed = time - *start;
    // Moved back already (this is the restart), or not a running timer.
    if (passed < 0.0 || passed >= 1.0) return time;
    while (time - *start < kShortestPass) {
        ::Sleep(1);
        time = g_clock(timer);
    }
    *start = time - 1.0;
    return time;
}

// Where the game keeps the pointer to { bool multiplayerLimitDisabled,
// bool inMultiplayer }.
const unsigned char* const* g_multiplayer = nullptr;

constexpr int kAny = -1;

template <size_t N>
bool Matches(const unsigned char* code, const int (&pattern)[N]) {
    for (size_t i = 0; i < N; ++i) {
        if (pattern[i] != kAny && code[i] != pattern[i]) return false;
    }
    return true;
}

// push rdi; sub rsp,40h; mov [rsp+58h],rbx; mov rbx,rcx; mov rcx,rdx;
// movaps [rsp+20h],xmm7; call PickMode; mov ecx,eax; mov [rbx+mode],eax;
// call SecondsForMode; lea rdi,[rbx+timer]; movaps xmm7,xmm0
constexpr int kLimiter[] = {
    0x40, 0x57, 0x48, 0x83, 0xEC, 0x40, 0x48, 0x89, 0x5C, 0x24, 0x58, 0x48, 0x8B, 0xD9,
    0x48, 0x8B, 0xCA, 0x0F, 0x29, 0x7C, 0x24, 0x20, 0xE8, kAny, kAny, kAny, kAny, 0x8B,
    0xC8, 0x89, 0x83, kAny, kAny, kAny, kAny, 0xE8, kAny, kAny, kAny, kAny, 0x48, 0x8D,
    0xBB, kAny, kAny, kAny, kAny, 0x0F, 0x28, 0xF8, 0x48, 0x8B, 0xCF, 0xE8};
constexpr size_t kPickModeCall = 23, kModeField = 31, kTimerField = 43, kElapsedCall = 54;

// Elapsed: push rbx; sub rsp,20h; mov rbx,rcx; call [rcx+clock]; subsd xmm0,[rbx]
constexpr int kElapsed[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B,
                            0xD9, 0xFF, 0x51, kAny, 0xF2, 0x0F, 0x5C, 0x03};
constexpr size_t kClockField = 11;

// In PickMode: mov rax,[multiplayer]; cmp byte [rax+1],0; je; cmp byte [rax],0
constexpr int kMultiplayer[] = {0x48, 0x8B, 0x05, kAny, kAny, kAny, kAny, 0x80,
                                0x78, 0x01, 0x00, 0x0F, 0x84, kAny, kAny, kAny,
                                kAny, 0x80, 0x38, 0x00};

template <typename T>
T At(const unsigned char* code, size_t offset) {
    T value;
    std::memcpy(&value, code + offset, sizeof(value));
    return value;
}

// 1 in multiplayer with the game's multiplayer limit on, 0 not, -1 unknown.
int MultiplayerLimited() {
    if (g_multiplayer == nullptr) return -1;
    const unsigned char* flags = *g_multiplayer;
    if (flags == nullptr) return 0;
    return flags[1] != 0 && flags[0] == 0 ? 1 : 0;
}

// Copies memory that may not be there.
bool Copy(void* to, const void* from, size_t size) {
    SIZE_T read = 0;
    return ::ReadProcessMemory(::GetCurrentProcess(), from, to, size, &read) && read == size;
}

const void* const* FindTable(HMODULE game, const char* name) {
    std::vector<const char*> names;
    const std::vector<rtti::VTable> tables = rtti::FindVTables(game, name + 4, &names);
    for (size_t i = 0; i < tables.size(); ++i) {
        if (tables[i].objectOffset == 0 && std::strcmp(names[i], name) == 0) {
            return tables[i].table;
        }
    }
    return nullptr;
}

// The object of class `table` that a pointer in the exe's writable data leads
// to. Null if there is none, or more than one.
unsigned char* FindStatic(uintptr_t base, const IMAGE_NT_HEADERS* nt, const void* table) {
    unsigned char* found = nullptr;
    const auto* section = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section) {
        if ((section->Characteristics & IMAGE_SCN_MEM_WRITE) == 0) continue;
        std::vector<uintptr_t> values(section->Misc.VirtualSize / sizeof(uintptr_t));
        if (values.empty() || !Copy(values.data(),
                                    reinterpret_cast<const void*>(base + section->VirtualAddress),
                                    values.size() * sizeof(uintptr_t))) {
            continue;
        }
        for (const uintptr_t value : values) {
            // A heap or static address, aligned.
            if ((value & 7) != 0 || value < 0x10000 || value > 0x7FFFFFFFFFFF) continue;
            const void* first = nullptr;
            if (!Copy(&first, reinterpret_cast<const void*>(value), sizeof(first)) ||
                first != table) {
                continue;
            }
            auto* object = reinterpret_cast<unsigned char*>(value);
            if (found != nullptr && found != object) return nullptr;
            found = object;
        }
    }
    return found;
}

// The object of class `table` that `owner` points to in its first fields.
unsigned char* FindMember(const unsigned char* owner, const void* table) {
    unsigned char* fields[0x200 / sizeof(void*)] = {};
    if (!Copy(fields, owner, sizeof(fields))) return nullptr;
    for (unsigned char* field : fields) {
        const void* first = nullptr;
        if (reinterpret_cast<uintptr_t>(field) % 8 == 0 && field != nullptr &&
            Copy(&first, field, sizeof(first)) && first == table) {
            return field;
        }
    }
    return nullptr;
}

// Finds the limiter function in the table and reads its offsets.
bool ReadLimiter(uintptr_t base, const IMAGE_NT_HEADERS* nt, const void* const* table) {
    const uintptr_t textBegin = base + nt->OptionalHeader.BaseOfCode;
    const uintptr_t textEnd = textBegin + nt->OptionalHeader.SizeOfCode - 0x400;
    const auto inCode = [&](uintptr_t p) { return p >= textBegin && p < textEnd; };
    for (size_t slot = 0; slot < 160; ++slot) {
        const auto address = reinterpret_cast<uintptr_t>(table[slot]);
        if (!inCode(address)) break;  // end of the table
        const auto* code = reinterpret_cast<const unsigned char*>(address);
        if (!Matches(code, kLimiter)) continue;
        g_modeOffset = At<uint32_t>(code, kModeField);
        g_timerOffset = At<uint32_t>(code, kTimerField);
        if (g_modeOffset > 0x4000 || g_timerOffset > 0x4000 || g_timerOffset % 8 != 0) break;
        const uintptr_t elapsed = address + kElapsedCall + 4 + At<int32_t>(code, kElapsedCall);
        if (!inCode(elapsed) ||
            !Matches(reinterpret_cast<const unsigned char*>(elapsed), kElapsed)) {
            break;
        }
        g_clockOffset = *reinterpret_cast<const unsigned char*>(elapsed + kClockField);
        if (g_clockOffset % 8 != 0) break;
        const uintptr_t pick = address + kPickModeCall + 4 + At<int32_t>(code, kPickModeCall);
        for (uintptr_t p = pick; inCode(pick) && p < pick + 0x200; ++p) {
            const auto* at = reinterpret_cast<const unsigned char*>(p);
            if (!Matches(at, kMultiplayer)) continue;
            g_multiplayer =
                reinterpret_cast<const unsigned char* const*>(p + 7 + At<int32_t>(at, 3));
            break;
        }
        return true;
    }
    return false;
}

}  // namespace

void FindFrameLimiter() {
    static int tries = 0;
    static bool done = false;
    if (done) return;
    const HMODULE game = ::GetModuleHandleW(nullptr);
    const auto base = reinterpret_cast<uintptr_t>(game);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    static const void* const* table = FindTable(game, ".?AVFrame11@@");
    static const void* const* appTable = FindTable(game, ".?AVCForza@@");
    static bool haveCode = false;
    if (table != nullptr && !haveCode) haveCode = ReadLimiter(base, nt, table);
    if (haveCode && appTable != nullptr) {
        const unsigned char* app = FindStatic(base, nt, appTable);
        if (unsigned char* object = app ? FindMember(app, table) : nullptr) {
            void** clock =
                reinterpret_cast<void**>(object + g_timerOffset + g_clockOffset);
            const auto target = reinterpret_cast<uintptr_t>(*clock);
            const uintptr_t text = base + nt->OptionalHeader.BaseOfCode;
            // Not set up yet: try again.
            if (target < text || target >= text + nt->OptionalHeader.SizeOfCode) return;
            done = true;
            g_clock = reinterpret_cast<ClockFn>(target);
            ::InterlockedExchangePointer(clock, reinterpret_cast<void*>(&ClockDetour));
            GVR_INFO("frame limit: found (mode +0x%X, timer +0x%X, multiplayer flag %s)",
                     g_modeOffset, g_timerOffset, g_multiplayer ? "found" : "not found");
            g_frame.store(object, std::memory_order_release);
            return;
        }
    }
    if (++tries < 60) return;
    done = true;
    GVR_WARN("frame limit: the game's limiter was not found (%s); its frame-rate limit stays",
             table == nullptr || appTable == nullptr ? "class" : haveCode ? "object" : "code");
}

void SkipFrameLimit() {
    unsigned char* object = g_frame.load(std::memory_order_acquire);
    if (object == nullptr) return;
    const uint32_t mode = At<uint32_t>(object, g_modeOffset);
    const int multiplayer = MultiplayerLimited();
    // The multiplayer limit is the game's rule for online races: left alone.
    // Where that cannot be told, only the two unlocked modes are skipped.
    const bool allowed = multiplayer == 0 || (multiplayer < 0 && mode <= 1);
    const bool skip = allowed && vr12::GetSettings().uncapFrameRate.load() &&
                      xr12::GetStats().sessionRunning;
    g_skip.store(skip, std::memory_order_relaxed);
    static uint64_t last = UINT64_MAX;
    const uint64_t now = static_cast<uint64_t>(mode) << 8 |
                         static_cast<uint64_t>(multiplayer + 1) << 1 | (skip ? 1 : 0);
    if (last != now) {
        last = now;
        GVR_INFO("frame limit: game mode %u (0 unlocked, 1 the monitor's rate, 60/61 = 60 fps, "
                 "30/31 = 30 fps, 144 multiplayer), multiplayer limit %d; %s",
                 mode, multiplayer, skip ? "skipped, the headset paces the game" : "in force");
    }
}

}  // namespace fmvr::forza
