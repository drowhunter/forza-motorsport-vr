#include "hooks/forza_fov.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <vector>

#include "common/rtti.h"
#include "common/util/log.h"
#include "common/vtable_hook.h"
#include "vr12_settings.h"

namespace fmvr::forza::fov {
namespace {

constexpr size_t kBaseOffset = 0x230;     // setting, radians, vertical
constexpr size_t kCurrentOffset = 0x180;  // this frame's value, setting + offset
constexpr size_t kMaxSlots = 96;

const void* g_table = nullptr;
// Written by the stubs (plain 8-byte store of rcx).
alignas(8) void* volatile g_lastThis = nullptr;
VTableHook g_hooks[kMaxSlots];
// Calls per slot (developer: which of the camera's functions run while paused).
alignas(8) volatile LONG64 g_calls[kMaxSlots] = {};
size_t g_slots = 0;

std::mutex g_mutex;
void* g_object = nullptr;
float g_original = 0.0f;
float g_written = 0.0f;
bool g_active = false;
int g_unlinked = 0;
float g_offset = 0.0f;
int g_linkedFrames = 0;
bool g_capLogged = false;
int g_framesSinceWrite = 0;  // the game applies a write a frame later
constexpr int kLearnFrames = 10;

bool ReadFloat(const void* object, size_t offset, float* out) {
    __try {
        *out = *reinterpret_cast<const float*>(static_cast<const uint8_t*>(object) + offset);
        return std::isfinite(*out);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool WriteFloat(void* object, size_t offset, float value) {
    __try {
        *reinterpret_cast<volatile float*>(static_cast<uint8_t*>(object) + offset) = value;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool IsDriverCamera(const void* object) {
    if (object == nullptr) return false;
    __try {
        return *static_cast<const void* const*>(object) == g_table;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool IsCode(const void* pointer) {
    MEMORY_BASIC_INFORMATION info{};
    if (::VirtualQuery(pointer, &info, sizeof(info)) != sizeof(info)) return false;
    if (info.AllocationBase != ::GetModuleHandleW(nullptr)) return false;
    const DWORD p = info.Protect & 0xFF;
    return p == PAGE_EXECUTE || p == PAGE_EXECUTE_READ || p == PAGE_EXECUTE_READWRITE ||
           p == PAGE_EXECUTE_WRITECOPY;
}

// mov rax, &g_lastThis ; mov [rax], rcx ; mov rax, &g_calls[s] ;
// lock inc qword [rax] ; mov rax, original ; jmp rax
// rax is neither an argument nor a callee-saved register, so the original
// sees exactly the call it would have seen (flags are not preserved across
// calls either).
void* MakeStub(uint8_t* at, void* original, size_t index) {
    const uint64_t slot = reinterpret_cast<uint64_t>(&g_lastThis);
    const uint64_t counter = reinterpret_cast<uint64_t>(&g_calls[index]);
    const uint64_t target = reinterpret_cast<uint64_t>(original);
    uint8_t* p = at;
    *p++ = 0x48; *p++ = 0xB8; std::memcpy(p, &slot, 8); p += 8;
    *p++ = 0x48; *p++ = 0x89; *p++ = 0x08;
    *p++ = 0x48; *p++ = 0xB8; std::memcpy(p, &counter, 8); p += 8;
    *p++ = 0xF0; *p++ = 0x48; *p++ = 0xFF; *p++ = 0x00;
    *p++ = 0x48; *p++ = 0xB8; std::memcpy(p, &target, 8); p += 8;
    *p++ = 0xFF; *p++ = 0xE0;
    return at;
}

void Restore(const char* why) {
    if (!g_active) return;
    if (IsDriverCamera(g_object)) {
        float base = 0.0f;
        if (ReadFloat(g_object, kBaseOffset, &base) && base == g_written) {
            WriteFloat(g_object, kBaseOffset, g_original);
        }
    }
    GVR_INFO("fov: cockpit camera back to the game's %.1f degrees (%s)",
             g_original * 57.29578f, why);
    g_active = false;
}

}  // namespace

bool Install() {
    const HMODULE game = ::GetModuleHandleW(nullptr);
    std::vector<const char*> names;
    const std::vector<rtti::VTable> tables = rtti::FindVTables(game, "CCamDriver@Camera@@", &names);
    for (size_t i = 0; i < tables.size(); ++i) {
        if (tables[i].objectOffset == 0 && std::strcmp(names[i], ".?AVCCamDriver@Camera@@") == 0) {
            g_table = tables[i].table;
            GVR_INFO("fov: Camera::CCamDriver vtable +0x%X", tables[i].tableRva);
        }
    }
    if (g_table == nullptr) {
        GVR_WARN("fov: Camera::CCamDriver not found -- the game keeps its own field of view");
        return false;
    }
    void** table = const_cast<void**>(static_cast<const void* const*>(g_table));
    size_t slots = 0;
    while (slots < kMaxSlots && IsCode(table[slots])) ++slots;
    auto* code = static_cast<uint8_t*>(
        ::VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (code == nullptr || slots == 0) return false;
    constexpr size_t kStubSize = 42;  // 96 stubs fit in the 4 KiB page
    for (size_t s = 0; s < slots; ++s) MakeStub(code + s * kStubSize, table[s], s);
    g_slots = slots;
    DWORD old = 0;
    ::VirtualProtect(code, 4096, PAGE_EXECUTE_READ, &old);
    ::FlushInstructionCache(::GetCurrentProcess(), code, 4096);
    size_t hooked = 0;
    for (size_t s = 0; s < slots; ++s) {
        if (g_hooks[s].InstallInTable(table, s, code + s * kStubSize)) ++hooked;
    }
    GVR_INFO("fov: %zu of %zu CCamDriver slots record the camera object", hooked, slots);
    return hooked > 0;
}

bool Available() { return g_table != nullptr; }

// Slot 5 runs once when the game switches to the cockpit camera, slot 6 once
// when it switches away (Steam race, 2026-12-22).
long long SwitchedOff() {
    constexpr size_t kOff = 6;
    return g_slots > kOff ? g_calls[kOff] : 0;
}

int DriverPausedState() {
    // Measured in Game Pass races (2026-12-14, 4 pauses): slots 7, 9, 10
    // run once a frame while driving and not at all in the pause menu, where
    // slot 8 runs once a frame instead. While a finished rewind waits for
    // "Resume From Here" both 7 and 8 run (2026-12-22): that is not paused.
    constexpr size_t kDriving = 7;
    constexpr size_t kPaused = 8;
    if (g_slots <= kPaused) return -1;
    static LONG64 lastDriving = 0;
    static LONG64 lastPaused = 0;
    static ULONGLONG lastTime = 0;
    static int state = -1;
    const ULONGLONG now = ::GetTickCount64();
    if (now - lastTime < 100) return state;
    lastTime = now;
    const LONG64 driving = g_calls[kDriving];
    const LONG64 paused = g_calls[kPaused];
    const LONG64 drivingCalls = driving - lastDriving;
    const LONG64 pausedCalls = paused - lastPaused;
    lastDriving = driving;
    lastPaused = paused;
    if (drivingCalls > 0) {
        state = 0;
    } else if (pausedCalls > 0) {
        state = 1;
    } else {
        state = -1;
    }
    return state;
}

void LogCallCounts(const char* label) {
    static LONG64 previous[kMaxSlots] = {};
    static ULONGLONG previousTime = 0;
    const ULONGLONG now = ::GetTickCount64();
    char line[1024];
    int length = 0;
    for (size_t s = 0; s < g_slots && length < 900; ++s) {
        const LONG64 calls = g_calls[s];
        const LONG64 delta = calls - previous[s];
        previous[s] = calls;
        if (delta != 0) length += sprintf_s(line + length, sizeof(line) - length, " %zu:%lld", s, delta);
    }
    line[length] = 0;
    GVR_INFO("fov: CCamDriver calls in the last %llu ms (%s):%s", now - previousTime, label, line);
    previousTime = now;
}

void Adjust(float desiredTanV, float renderedTanV) {
    if (!vr12::GetSettings().matchFov.load() || g_table == nullptr) return;
    if (!(desiredTanV > 0.1f && renderedTanV > 0.05f)) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    void* object = g_lastThis;
    if (object != g_object) {
        if (g_active) Restore("camera object replaced");
        g_object = object;
        g_unlinked = 0;
        g_linkedFrames = 0;
    }
    if (!IsDriverCamera(object)) return;
    float base = 0.0f;
    float current = 0.0f;
    if (!ReadFloat(object, kBaseOffset, &base) || !ReadFloat(object, kCurrentOffset, &current)) {
        return;
    }
    if (g_active && base != g_written) {
        // The game (its settings menu) wrote a new value: learn again.
        g_active = false;
    }
    const float desired = 2.0f * std::atan(desiredTanV);
    if (!g_active) {
        // Learn the game's offset (setting -> rendered) from frames where this
        // camera is the one rendered, before changing anything. Later frames
        // cannot tell: the game caps the rendered value (about 90.7 degrees).
        const float rendered = 2.0f * std::atan(renderedTanV);
        const float candidate = current - base;
        const bool linked = std::fabs(current - rendered) < 0.003f;
        if (!linked || std::fabs(candidate - g_offset) > 1e-4f) {
            g_offset = linked ? candidate : 0.0f;
            g_linkedFrames = linked ? 1 : 0;
            return;
        }
        if (++g_linkedFrames < kLearnFrames) return;
        g_original = base;
        g_active = true;
        g_capLogged = false;
    }
    const float target = std::clamp(desired - g_offset, 0.35f, 2.7f);
    if (std::fabs(target - base) > 1e-4f) {
        WriteFloat(object, kBaseOffset, target);
        g_written = target;
        g_framesSinceWrite = 0;
        GVR_INFO("fov: cockpit camera set to %.1f degrees (game had %.1f, adds %.1f) to render "
                 "%.1f vertical for the headset",
                 target * 57.29578f, g_original * 57.29578f, g_offset * 57.29578f,
                 desired * 57.29578f);
    } else {
        g_written = base;
        const float rendered = 2.0f * std::atan(renderedTanV);
        if (g_framesSinceWrite < 10) ++g_framesSinceWrite;
        if (!g_capLogged && g_framesSinceWrite >= 10 && rendered < desired - 0.01f &&
            std::fabs(current - rendered) < 0.003f) {
            g_capLogged = true;
            GVR_INFO("fov: the game renders at most %.1f degrees vertical; the headset's %.1f "
                     "is cropped to it",
                     rendered * 57.29578f, desired * 57.29578f);
        }
    }
}

namespace {
// Why the cockpit test failed, at most once a second (immersive drop-outs).
void LogCockpitTest(const char* why, const void* object, float current, float rendered) {
    // Only when the reason, camera or values change (rounded to 0.5 degree),
    // at most 300 lines.
    static const void* lastObject = nullptr;
    static const char* lastWhy = nullptr;
    static int lastCurrent = -1;
    static int lastRendered = -1;
    static int count = 0;
    const int c = static_cast<int>(current * 57.29578f * 2.0f);
    const int r = static_cast<int>(rendered * 57.29578f * 2.0f);
    if (count >= 300 || (why == lastWhy && object == lastObject && c == lastCurrent &&
                         r == lastRendered)) {
        return;
    }
    lastWhy = why;
    lastObject = object;
    lastCurrent = c;
    lastRendered = r;
    ++count;
    float base = 0.0f;
    if (object != nullptr) ReadFloat(object, kBaseOffset, &base);
    GVR_INFO("fov: cockpit test failed (%s): camera %p, base %.2f, current %.2f, rendered %.2f "
             "degrees, active %d", why, object, base * 57.29578f, current * 57.29578f,
             rendered * 57.29578f, g_active ? 1 : 0);
}
}  // namespace

bool CockpitRendered(float renderedTanV) {
    if (g_table == nullptr || !(renderedTanV > 0.05f)) return false;
    void* object = g_lastThis;
    const float rendered = 2.0f * std::atan(renderedTanV);
    if (!IsDriverCamera(object)) {
        LogCockpitTest("last camera call not CCamDriver", object, 0.0f, rendered);
        return false;
    }
    float current = 0.0f;
    if (!ReadFloat(object, kCurrentOffset, &current)) return false;
    if (std::fabs(current - rendered) < 0.003f) return true;
    // Widened by us past the game's cap (about 90.7 degrees vertical).
    std::lock_guard<std::mutex> lock(g_mutex);
    const bool widened = g_active && object == g_object && current > rendered && rendered > 1.50f;
    if (!widened) LogCockpitTest("fov differs", object, current, rendered);
    return widened;
}

void Release() {
    std::lock_guard<std::mutex> lock(g_mutex);
    Restore("no head-tracked view");
}

}  // namespace fmvr::forza::fov
