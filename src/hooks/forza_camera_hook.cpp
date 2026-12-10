#include "hooks/forza_camera_hook.h"

#include <windows.h>

#include <atomic>
#include <cstring>
#include <vector>

#include "common/rtti.h"
#include "common/util/log.h"
#include "common/vtable_hook.h"
#include "common/xr_math.h"
#include "memory/dx12_camera_transform.h"
#include "vr12_settings.h"

namespace fmvr::forza {
namespace {

std::atomic<bool> g_active{false};

// RTTI names from the earlier ForzaMotorsportVR attempt's static census
// (D:\_vrsrc\ForzaMotorsportVR\docs\CAMERA_FINDINGS.md). Leads only.
const char* const kCameraClasses[] = {
    "CPresentationCamera",
    "CCamCockpit@Camera",
    "CCamDriver@Camera",
    "ICamera@Camera",
    "CPresentationView",
    "TrackPresentation",
};

// ---------------------------------------------------------------------------
// Camera seam probe (camera_probe in forzavr.ini; off by default).
//
// Static reading of the real CPresentationCamera table (docs/ENGINE-NOTES.md
// "Camera"): slots 40 / 42 / 43 / 44 each take (this, const float[16]*) and
// copy the matrix into one of four blocks at +0x20 / +0x60 / +0xA0 / +0xE0;
// slot 40 also sets a dirty byte at +0x2E0. By the order of the deferred
// command classes they are probably SetViewTransform, SetProjectionTransform,
// SetReverseDepthProjectionTransform and SetCameraTransform. Unproven.
//
// Probe level 1 only logs. Level 40..45 also composes the held developer test
// pose (F6 lean, F7 look left, F8 look up; F9 halves the projection scale) on
// a copy of the matrix passed to that slot. The game's own matrix is never
// written. The seam is proven when the screenshot changes.
// ---------------------------------------------------------------------------

constexpr size_t kProbeSlots[] = {40, 42, 43, 44};
constexpr size_t kProbeCount = sizeof(kProbeSlots) / sizeof(kProbeSlots[0]);
constexpr ULONGLONG kSummaryEveryMs = 2000;
constexpr ULONGLONG kSummaryForMs = 60000;
constexpr int kMaxObjects = 32;

using SetMatrixFn = void*(__fastcall*)(void* self, const float* matrix);

VTableHook g_hooks[kProbeCount];
int g_applySlot = 0;

struct Seen {
    void* object;
    unsigned calls[kProbeCount];
};
SRWLOCK g_lock = SRWLOCK_INIT;
Seen g_seen[kMaxObjects];
int g_seenCount = 0;
ULONGLONG g_firstCall = 0;
ULONGLONG g_lastSummary = 0;
bool g_summaryDone = false;
bool g_appliedLogged = false;

bool SafeCopyMatrix(const float* source, float* out) {
    __try {
        std::memcpy(out, source, 16 * sizeof(float));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void LogMatrix(const char* what, size_t slot, const void* object, const float* m) {
    GVR_INFO("camera probe: %s slot %zu obj %p\n"
             "  [% .4f % .4f % .4f % .4f]\n  [% .4f % .4f % .4f % .4f]\n"
             "  [% .4f % .4f % .4f % .4f]\n  [% .4f % .4f % .4f % .4f]",
             what, slot, object, m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], m[9],
             m[10], m[11], m[12], m[13], m[14], m[15]);
}

// Logs the first matrix each object sends through each slot, and every two
// seconds (for the first minute) which objects call which slots how often.
void Record(size_t index, void* object, const float* matrix) {
    const ULONGLONG now = ::GetTickCount64();
    float copy[16];
    bool first = false;
    ::AcquireSRWLockExclusive(&g_lock);
    if (g_firstCall == 0) {
        g_firstCall = g_lastSummary = now;
    }
    Seen* seen = nullptr;
    for (int i = 0; i < g_seenCount; ++i) {
        if (g_seen[i].object == object) {
            seen = &g_seen[i];
            break;
        }
    }
    if (seen == nullptr && g_seenCount < kMaxObjects) {
        seen = &g_seen[g_seenCount++];
        *seen = Seen{object, {}};
    }
    if (seen != nullptr) {
        first = seen->calls[index]++ == 0;
    }
    bool summarise = false;
    if (!g_summaryDone && now - g_lastSummary >= kSummaryEveryMs) {
        g_lastSummary = now;
        summarise = true;
        g_summaryDone = now - g_firstCall >= kSummaryForMs;
    }
    Seen snapshot[kMaxObjects];
    const int count = g_seenCount;
    if (summarise) {
        std::memcpy(snapshot, g_seen, sizeof(Seen) * static_cast<size_t>(count));
    }
    ::ReleaseSRWLockExclusive(&g_lock);

    if (first && SafeCopyMatrix(matrix, copy)) {
        LogMatrix("first matrix", kProbeSlots[index], object, copy);
    }
    if (summarise) {
        GVR_INFO("camera probe: %d camera objects after %llu ms", count, now - g_firstCall);
        for (int i = 0; i < count; ++i) {
            GVR_INFO("  obj %p calls: s40 %u, s42 %u, s43 %u, s44 %u", snapshot[i].object,
                     snapshot[i].calls[0], snapshot[i].calls[1], snapshot[i].calls[2],
                     snapshot[i].calls[3]);
        }
    }
}

// Row-vector 4x4 product: out = a * b.
void Multiply4(const float* a, const float* b, float* out) {
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) {
                sum += a[r * 4 + k] * b[k * 4 + c];
            }
            out[r * 4 + c] = sum;
        }
    }
}

// The held test pose as a row-vector rigid transform H (rows: the rotated
// right / up / back axes, then the offset), and its inverse.
bool TestPose(float* h, float* inverse) {
    using namespace xrmath;
    constexpr float kLean = 0.3f;
    constexpr float kLeft = 0.5235988f;
    constexpr float kUp = 0.3490659f;
    const unsigned keys = mem::CameraTestKeys();
    if ((keys & 7u) == 0) {
        return false;
    }
    XrQuaternionf q{0, 0, 0, 1};
    if (keys & 2u) {
        q = Multiply(q, FromAxisAngle({0.0f, 1.0f, 0.0f}, kLeft));
    }
    if (keys & 4u) {
        q = Multiply(q, FromAxisAngle({1.0f, 0.0f, 0.0f}, kUp));
    }
    const Vec3 axes[3] = {Rotate(q, Vec3{1, 0, 0}), Rotate(q, Vec3{0, 1, 0}),
                          Rotate(q, Vec3{0, 0, 1})};
    const float t[3] = {(keys & 1u) ? kLean : 0.0f, 0.0f, 0.0f};
    std::memset(h, 0, 16 * sizeof(float));
    std::memset(inverse, 0, 16 * sizeof(float));
    for (int r = 0; r < 3; ++r) {
        const float row[3] = {axes[r].x, axes[r].y, axes[r].z};
        for (int c = 0; c < 3; ++c) {
            h[r * 4 + c] = row[c];
            inverse[c * 4 + r] = row[c];  // transpose
        }
    }
    h[12] = t[0];
    h[13] = t[1];
    h[14] = t[2];
    h[15] = inverse[15] = 1.0f;
    // inverse translation = -t * R^T
    for (int c = 0; c < 3; ++c) {
        inverse[12 + c] = -(t[0] * inverse[0 * 4 + c] + t[1] * inverse[1 * 4 + c] +
                            t[2] * inverse[2 * 4 + c]);
    }
    return true;
}

// Returns the matrix to hand on: the game's own, or a modified copy in
// `scratch` when this slot is the one being tested and a test key is held.
const float* Probe(size_t index, void* self, const float* matrix, float* scratch) {
    Record(index, self, matrix);
    const size_t slot = kProbeSlots[index];
    if (static_cast<int>(slot) != g_applySlot || !SafeCopyMatrix(matrix, scratch)) {
        return matrix;
    }
    float original[16];
    std::memcpy(original, scratch, sizeof(original));
    bool changed = false;
    if (slot == 42 || slot == 43) {
        if (mem::CameraTestKeys() & 8u) {  // F9: zoom out by halving the x / y scale
            scratch[0] *= 0.5f;
            scratch[5] *= 0.5f;
            changed = true;
        }
    } else {
        float h[16];
        float hInverse[16];
        if (TestPose(h, hInverse)) {
            // Slot 44 assumed a camera-to-world matrix: W' = H * W.
            // Slot 40 assumed its inverse, world-to-view:  V' = V * H^-1.
            if (slot == 44) {
                Multiply4(h, original, scratch);
            } else {
                Multiply4(original, hInverse, scratch);
            }
            changed = true;
        }
    }
    if (changed != g_appliedLogged) {
        g_appliedLogged = changed;
        if (changed) {
            LogMatrix("test pose applied, before", slot, self, original);
            LogMatrix("test pose applied, after", slot, self, scratch);
        } else {
            GVR_INFO("camera probe: test pose released (slot %zu)", slot);
        }
    }
    return changed ? scratch : matrix;
}

template <size_t Index>
void* __fastcall SetMatrixDetour(void* self, const float* matrix) {
    float scratch[16];
    const float* passed = Probe(Index, self, matrix, scratch);
    return g_hooks[Index].Original<SetMatrixFn>()(self, passed);
}

void* const kDetours[kProbeCount] = {
    reinterpret_cast<void*>(&SetMatrixDetour<0>),
    reinterpret_cast<void*>(&SetMatrixDetour<1>),
    reinterpret_cast<void*>(&SetMatrixDetour<2>),
    reinterpret_cast<void*>(&SetMatrixDetour<3>),
};

// The real (not deferred) CPresentationCamera table: the class itself, at
// object offset 0. Located by RTTI so a game update does not need an RVA.
void** FindPresentationCameraTable() {
    const HMODULE game = ::GetModuleHandleW(nullptr);
    std::vector<const char*> names;
    const std::vector<rtti::VTable> tables =
        rtti::FindVTables(game, "CPresentationCamera@@", &names);
    for (size_t i = 0; i < tables.size(); ++i) {
        if (tables[i].objectOffset == 0 &&
            std::strcmp(names[i], ".?AVCPresentationCamera@@") == 0) {
            GVR_INFO("camera probe: CPresentationCamera vtable +0x%X", tables[i].tableRva);
            return const_cast<void**>(tables[i].table);
        }
    }
    GVR_WARN("camera probe: CPresentationCamera vtable not found");
    return nullptr;
}

void InstallProbe(int level) {
    void** table = FindPresentationCameraTable();
    if (table == nullptr) {
        return;
    }
    g_applySlot = level >= 40 ? level : 0;
    int hooked = 0;
    for (size_t i = 0; i < kProbeCount; ++i) {
        hooked += g_hooks[i].InstallInTable(table, kProbeSlots[i], kDetours[i]) ? 1 : 0;
    }
    GVR_INFO("camera probe: %d of %zu setter slots hooked; test pose goes to %s", hooked,
             kProbeCount, g_applySlot ? "the slot below" : "no slot (log only)");
    if (g_applySlot) {
        GVR_INFO("camera probe: applying developer test keys to slot %d (enable Developer "
                 "keys in the Debug tab)",
                 g_applySlot);
    }
}

void LogCameraTables() {
    const HMODULE game = ::GetModuleHandleW(nullptr);
    for (const char* fragment : kCameraClasses) {
        std::vector<const char*> names;
        const std::vector<rtti::VTable> tables = rtti::FindVTables(game, fragment, &names);
        if (tables.empty()) {
            GVR_INFO("camera census: no vtable for '%s'", fragment);
            continue;
        }
        for (size_t i = 0; i < tables.size() && i < 24; ++i) {
            GVR_INFO("camera census: %s vtable +0x%X (object offset 0x%X)", names[i],
                     tables[i].tableRva, tables[i].objectOffset);
        }
        if (tables.size() > 24) {
            GVR_INFO("camera census: '%s' has %zu more tables", fragment, tables.size() - 24);
        }
    }
}

DWORD WINAPI CensusThread(LPVOID parameter) {
    // Off the start-up path: the scans read tens of megabytes of .rdata.
    const int level = static_cast<int>(reinterpret_cast<intptr_t>(parameter));
    if (level > 0) {
        InstallProbe(level);
        LogCameraTables();
    }
    return 0;
}

}  // namespace

bool InstallCameraHook() {
    const int level = vr12::GetSettings().cameraProbe.load();
    if (level > 0) {
        if (HANDLE thread = ::CreateThread(nullptr, 0, &CensusThread,
                                           reinterpret_cast<LPVOID>(static_cast<intptr_t>(level)),
                                           0, nullptr)) {
            ::CloseHandle(thread);
        }
    }
    GVR_WARN("camera: no proven Forza Motorsport camera seam yet -- the headset shows the game "
             "on a virtual screen (no head-tracked cockpit). camera_probe=%d. See "
             "docs/STATUS.md.",
             level);
    return false;
}

void RemoveCameraHook() {
    for (VTableHook& hook : g_hooks) {
        hook.Remove();
    }
    g_active.store(false);
}

bool CameraHookActive() { return g_active.load(); }

}  // namespace fmvr::forza
