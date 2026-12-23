#include "hooks/forza_camera_hook.h"

#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstring>
#include <utility>
#include <vector>

#include "common/rtti.h"
#include "common/util/log.h"
#include "common/util/paths.h"
#include "common/vtable_hook.h"
#include "common/xr_math.h"
#include "memory/dx12_camera_transform.h"
#include "openxr/xr_head_tracker.h"
#include "hooks/forza_fov.h"
#include "integrations/upscaler_guides.h"
#include "vr12_game.h"
#include "vr12_settings.h"

namespace fmvr::forza {
namespace {

std::atomic<bool> g_active{false};
bool g_seamEnabled = true;
int g_probeLevel = 0;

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
// pose (F1 lean, F2 look left, F3 look up; F4 halves the projection scale) on
// a copy of the matrix passed to that slot. The game's own matrix is never
// written. The seam is proven when the screenshot changes.
// ---------------------------------------------------------------------------

constexpr size_t kProbeSlots[] = {40, 42, 43, 44};
constexpr size_t kProbeCount = sizeof(kProbeSlots) / sizeof(kProbeSlots[0]);
constexpr ULONGLONG kSummaryEveryMs = 2000;
constexpr ULONGLONG kSummaryForMs = 60000;
constexpr int kMaxObjects = 64;

using SetMatrixFn = void*(__fastcall*)(void* self, const float* matrix);

VTableHook g_hooks[kProbeCount];
std::atomic<int> g_applySlot{0};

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
std::atomic<bool> g_dumpAll{false};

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

// The first 0x300 bytes of a camera object, as floats, once (after its
// first slot-40 call), to tell the main view from the mirror and the rest.
// Developer: the main view, its CPresentation (+0x8) and CarPresentation
// (+0x2F0), 0x1000 bytes each, to forzavr_dump_N.bin next to the DLL (pause
// hunt; the float dump loses pointers).
bool CopyRaw(const uint8_t* object, uint8_t* out, size_t size) {
    __try {
        std::memcpy(out, object, size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

const uint8_t* ReadPointer(const uint8_t* at) {
    __try {
        return *reinterpret_cast<const uint8_t* const*>(at);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

void RawDump(const uint8_t* view) {
    static int index = 0;
    wchar_t name[64];
    swprintf_s(name, L"forzavr_dump_%02d.bin", index++);
    FILE* file = nullptr;
    if (_wfopen_s(&file, fmvr::ModuleFile(name).c_str(), L"wb") != 0 || file == nullptr) return;
    static uint8_t block[0x1000];
    const uint8_t* objects[3] = {view, ReadPointer(view + 0x8), ReadPointer(view + 0x2F0)};
    for (const uint8_t* object : objects) {
        std::memset(block, 0, sizeof(block));
        if (object != nullptr) CopyRaw(object, block, sizeof(block));
        std::fwrite(block, 1, sizeof(block), file);
    }
    std::fclose(file);
    GVR_INFO("camera: raw dump %ls", name);
}

void DumpObject(const void* object) {
    float block[0x400 / 4];
    __try {
        std::memcpy(block, object, sizeof(block));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    // Pointers in the object that lead to polymorphic objects of the game
    // (owner, view, ...), by class name.
    const HMODULE game = ::GetModuleHandleW(nullptr);
    const auto* qwords = reinterpret_cast<const void* const*>(block);
    for (int i = 0; i < 0x400 / 8; ++i) {
        const void* pointer = qwords[i];
        if (pointer == nullptr || reinterpret_cast<uintptr_t>(pointer) < 0x10000) {
            continue;
        }
        if (const char* name = rtti::ClassNameOf(game, pointer)) {
            GVR_INFO("camera probe: obj %p +0x%03X -> %p %s", object, i * 8, pointer, name);
        }
    }
    for (int row = 0; row < 0x400 / 64; ++row) {
        const float* f = block + row * 16;
        GVR_INFO("camera probe: obj %p +0x%03X: %g %g %g %g | %g %g %g %g | %g %g %g %g | %g %g %g %g",
                 object, row * 64, f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9],
                 f[10], f[11], f[12], f[13], f[14], f[15]);
    }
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
    if (first && index == 0) {
        DumpObject(object);
    }
    if (g_dumpAll.exchange(false)) {
        GVR_INFO("camera probe: dump of %d objects (Delete key)", count);
        Seen all[kMaxObjects];
        ::AcquireSRWLockShared(&g_lock);
        const int n = g_seenCount;
        std::memcpy(all, g_seen, sizeof(Seen) * static_cast<size_t>(n));
        ::ReleaseSRWLockShared(&g_lock);
        for (int i = 0; i < n; ++i) {
            GVR_INFO("  obj %p calls: s40 %u, s42 %u, s43 %u, s44 %u", all[i].object,
                     all[i].calls[0], all[i].calls[1], all[i].calls[2], all[i].calls[3]);
            DumpObject(all[i].object);
        }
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
// Insert (developer keys on) cycles the slot the test pose goes to: off, 40, 44,
// 42 (projection; F4 zooms), so each can be tried without a restart.
void PollApplySlotKey() {
    static std::atomic<bool> wasDown{false};
    const bool down = vr12::GetSettings().devKeys.load() &&
                      (::GetAsyncKeyState(VK_INSERT) & 0x8000) != 0;
    if (down && !wasDown.exchange(true)) {
        static const int kCycle[] = {0, 40, 44, 42};
        int next = 0;
        for (int i = 0; i < 4; ++i) {
            if (kCycle[i] == g_applySlot.load()) {
                next = kCycle[(i + 1) % 4];
            }
        }
        g_applySlot.store(next);
        GVR_INFO("camera probe: test pose now goes to slot %d (0 = none)", next);
    } else if (!down) {
        wasDown.store(false);
    }
    static std::atomic<bool> delWasDown{false};
    const bool del = vr12::GetSettings().devKeys.load() &&
                     (::GetAsyncKeyState(VK_DELETE) & 0x8000) != 0;
    if (del && !delWasDown.exchange(true)) {
        g_dumpAll.store(true);
    } else if (!del) {
        delWasDown.store(false);
    }
}

const float* Probe(size_t index, void* self, const float* matrix, float* scratch) {
    Record(index, self, matrix);
    if (index == 0) {
        PollApplySlotKey();
    }
    const size_t slot = kProbeSlots[index];
    if (static_cast<int>(slot) != g_applySlot.load() || !SafeCopyMatrix(matrix, scratch)) {
        return matrix;
    }
    float original[16];
    std::memcpy(original, scratch, sizeof(original));
    bool changed = false;
    if (slot == 42 || slot == 43) {
        if (mem::CameraTestKeys() & 8u) {  // F4: zoom out by halving the x / y scale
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


// ---------------------------------------------------------------------------
// The seam (proven 2026-12-10 by screenshot difference, docs/ENGINE-NOTES.md):
// slot 40 receives the main view's world-to-view matrix, row vectors, in a
// LEFT-handed frame (camera looks down +Z of the view). Composing a head pose
// there moves the picture, culling included. OpenXR poses are right-handed
// (-Z forward), so they are mirrored in Z first: q -> (-x, -y, z, w),
// p -> (x, y, -z).
//
// The main view is told apart by the fields the presentation camera keeps:
// +0x174 aspect ratio and +0x178 vertical field of view in degrees. The
// rear-view mirror is 3 : 1 at 15 degrees, reflection cube faces 1 : 1 at
// exactly 90, shadow views are orthographic (field of view 90, aspect 1).
// ---------------------------------------------------------------------------

constexpr ULONGLONG kImmersiveTimeoutMs = 500;
constexpr ULONGLONG kSettleMs = 1500;
constexpr ULONGLONG kNewViewMs = 6000;
std::atomic<ULONGLONG> g_mainViewSince{0};
std::atomic<void*> g_mainView{nullptr};
std::atomic<ULONGLONG> g_mainSeen{0};
std::atomic<bool> g_immersive{false};
// Loading screen (see Tick): how often the cockpit camera had been switched
// off when the main view appeared, and how far the view has travelled since.
std::atomic<long long> g_switchedOffAtNewView{0};
std::atomic<float> g_viewTravel{0.0f};

// The distance the main view has moved, in metres. Jumps (the car being put
// on the grid) do not count: 3 m a call is far above any car's speed.
void TrackTravel(const float* view, bool newView) {
    static float last[3] = {};
    float at[3];
    for (int i = 0; i < 3; ++i) {
        at[i] = -(view[12] * view[i * 4] + view[13] * view[i * 4 + 1] + view[14] * view[i * 4 + 2]);
    }
    const float step = std::sqrt((at[0] - last[0]) * (at[0] - last[0]) +
                                 (at[1] - last[1]) * (at[1] - last[1]) +
                                 (at[2] - last[2]) * (at[2] - last[2]));
    std::memcpy(last, at, sizeof(last));
    if (newView) {
        g_viewTravel.store(0.0f);
    } else if (step < 3.0f) {
        g_viewTravel.store(g_viewTravel.load() + step);
    }
}
std::atomic<bool> g_poseLogged{false};

bool ReadFloat(const void* object, size_t offset, float* out) {
    __try {
        *out = *reinterpret_cast<const float*>(static_cast<const uint8_t*>(object) + offset);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool LooksLikeMainView(const void* object) {
    float aspect = 0.0f;
    float fov = 0.0f;
    if (!ReadFloat(object, 0x174, &aspect) || !ReadFloat(object, 0x178, &fov)) {
        return false;
    }
    if (!(fov >= 20.0f && fov <= 170.0f) || !(aspect > 0.3f && aspect < 4.0f)) {
        return false;
    }
    const bool cubeFace = std::fabs(aspect - 1.0f) < 1e-3f && std::fabs(fov - 90.0f) < 1e-3f;
    return !cubeFace;
}

// Rigid transform in row-vector form (rows: rotated x / y / z axes, then the
// offset) and its inverse.
void Rigid(const XrQuaternionf& q, const float* t, float* h, float* inverse) {
    using namespace xrmath;
    const Vec3 axes[3] = {Rotate(q, Vec3{1, 0, 0}), Rotate(q, Vec3{0, 1, 0}),
                          Rotate(q, Vec3{0, 0, 1})};
    std::memset(h, 0, 16 * sizeof(float));
    std::memset(inverse, 0, 16 * sizeof(float));
    for (int r = 0; r < 3; ++r) {
        const float row[3] = {axes[r].x, axes[r].y, axes[r].z};
        for (int c = 0; c < 3; ++c) {
            h[r * 4 + c] = row[c];
            inverse[c * 4 + r] = row[c];
        }
    }
    h[12] = t[0];
    h[13] = t[1];
    h[14] = t[2];
    h[15] = inverse[15] = 1.0f;
    for (int c = 0; c < 3; ++c) {
        inverse[12 + c] = -(t[0] * inverse[0 * 4 + c] + t[1] * inverse[1 * 4 + c] +
                            t[2] * inverse[2 * 4 + c]);
    }
}

// The pose for the frame being built (right-handed, OpenXR): one eye of the
// headset on track, with the held developer test pose on top. False when
// there is nothing to apply.
thread_local bool g_trackedThisCall = false;
thread_local float g_eyeTanV = 0.0f;

bool SeamPose(XrPosef* pose) {
    using namespace xrmath;
    const unsigned keys = mem::CameraTestKeys();
    xr12::RenderEye eye;
    const bool tracked = g_immersive.load() && xr12::AcquireRenderEye(&eye);
    g_trackedThisCall = tracked;
    g_eyeTanV = tracked ? eye.tanHalfVertical : 0.0f;
    if (tracked) {
        *pose = eye.pose;
    } else {
        *pose = XrPosef{{0, 0, 0, 1}, {0, 0, 0}};
        if ((keys & 7u) == 0) {
            return false;
        }
    }
    if (keys & 1u) {
        pose->position.x += 0.3f;
    }
    if (keys & 2u) {  // look left: +30 degrees about +Y (right-handed)
        pose->orientation = Multiply(pose->orientation, FromAxisAngle({0, 1, 0}, 0.5235988f));
    }
    if (keys & 4u) {  // look up: +20 degrees about +X
        pose->orientation = Multiply(pose->orientation, FromAxisAngle({1, 0, 0}, 0.3490659f));
    }
    return true;
}

// AFW needs the camera the eye was rendered from, before the head pose:
// camera-to-world with rows right, up, backward and the position, in game
// units (xr12::SetRenderCameraBase, the GridLegendsVR convention). The seam's
// view matrix V is world-to-view in row-vector form with a left-handed view
// (+z forward), so view axis k in the world is column k of V, backward is
// minus the forward column, and the position solves p * R + t = 0.
// False when V is not a rigid transform.
bool CameraBase(const float* view, float* base) {
    for (int i = 0; i < 16; ++i) {
        if (!std::isfinite(view[i])) return false;
    }
    float axes[3][3];
    for (int k = 0; k < 3; ++k) {
        for (int i = 0; i < 3; ++i) axes[k][i] = view[i * 4 + k];
        const float length = std::sqrt(axes[k][0] * axes[k][0] + axes[k][1] * axes[k][1] +
                                       axes[k][2] * axes[k][2]);
        if (std::fabs(length - 1.0f) > 1e-2f) return false;
    }
    std::memset(base, 0, 16 * sizeof(float));
    for (int i = 0; i < 3; ++i) {
        base[0 + i] = axes[0][i];
        base[4 + i] = axes[1][i];
        base[8 + i] = -axes[2][i];
        base[12 + i] = -(view[12] * view[i * 4 + 0] + view[13] * view[i * 4 + 1] +
                         view[14] * view[i * 4 + 2]);
    }
    base[15] = 1.0f;
    return true;
}

// Hands AFW the pre-head camera and the clip planes DLSS was given (the depth
// buffer's planes) for the eye just acquired. Without these the head tracker
// drops every captured depth / motion-vector set.
void RecordAfwCamera(const float* view) {
    if (!vr12::GetSettings().afwEnabled.load() || mem::CameraTestKeys() != 0) return;
    float base[16];
    if (!CameraBase(view, base)) {
        static std::atomic<bool> logged{false};
        if (!logged.exchange(true)) GVR_WARN("camera: view matrix not rigid; AFW camera skipped");
        return;
    }
    xr12::SetRenderCameraBase(base);
    guides::DlssCamera dlss;
    if (guides::LastDlssCamera(&dlss)) {
        xr12::SetRenderClipPlanes(dlss.nearPlane, dlss.farPlane);
        static std::atomic<bool> logged{false};
        if (!logged.exchange(true)) {
            GVR_INFO("camera: AFW camera recorded (position %.2f %.2f %.2f, DLSS near %.3f far %.1f)",
                     base[12], base[13], base[14], dlss.nearPlane, dlss.farPlane);
        }
    }
}

// V' = V * H^-1, H the head pose in the game's left-handed view frame.
void ApplySeam(const float* view, float* out) {
    XrPosef pose;
    if (!SeamPose(&pose)) {
        std::memcpy(out, view, 16 * sizeof(float));
        if (g_poseLogged.exchange(false)) {
            GVR_INFO("camera: head pose no longer applied");
        }
        return;
    }
    const vr12::Settings& settings = vr12::GetSettings();
    const float scale = settings.unitsPerMetre.load();
    const XrQuaternionf q{-pose.orientation.x, -pose.orientation.y, pose.orientation.z,
                          pose.orientation.w};
    const float t[3] = {(pose.position.x + settings.seatX.load()) * scale,
                        (pose.position.y + settings.seatY.load()) * scale,
                        -(pose.position.z + settings.seatZ.load()) * scale};
    float h[16];
    float hInverse[16];
    Rigid(q, t, h, hInverse);
    Multiply4(view, hInverse, out);
    if (g_trackedThisCall) {
        RecordAfwCamera(view);
        float m00 = 0.0f;
        float m11 = 0.0f;
        if (ReadFloat(g_mainView.load(), 0x60, &m00) && ReadFloat(g_mainView.load(), 0x74, &m11) &&
            m00 > 0.0f && m11 > 0.0f) {
            xr12::SetRenderedTangents(1.0f / m00, 1.0f / m11);
            fov::Adjust(g_eyeTanV, 1.0f / m11);
        }
    }
    if (!g_poseLogged.exchange(true)) {
        GVR_INFO("camera: head pose applied to the main view");
    }
}

// Developer experiment: while Page Up is held, the main view's projection
// blocks (+0x60 and +0xA0) get 30% smaller scale factors (a wider view), to
// see whether the renderer reads them after slot 40. Not restored: the game
// rewrites them every frame if they are only a copy.
void FovExperiment(void* main) {
    static bool active = false;
    const bool down = vr12::GetSettings().devKeys.load() &&
                      (::GetAsyncKeyState(VK_PRIOR) & 0x8000) != 0;
    if (down != active) {
        active = down;
        GVR_INFO("camera: projection experiment %s", down ? "on" : "off");
    }
    if (!down) {
        return;
    }
    auto* bytes = static_cast<uint8_t*>(main);
    for (const size_t block : {size_t{0x60}, size_t{0xA0}}) {
        auto* m = reinterpret_cast<float*>(bytes + block);
        // Only while the block still holds the game's own values (one shrink
        // per game write).
        static thread_local float last[2][2] = {};
        float* seen = last[block == 0x60 ? 0 : 1];
        if (m[0] != seen[0] || m[5] != seen[1]) {
            m[0] *= 0.7f;
            m[5] *= 0.7f;
            seen[0] = m[0];
            seen[1] = m[5];
        }
    }
}

std::atomic<ULONGLONG> g_cockpitSeen{0};
std::atomic<unsigned> g_mainRejected{0};
std::atomic<float> g_rejectedAspect{0.0f};
std::atomic<float> g_rejectedFov{0.0f};

bool OnSeamCall(void* self, const float* matrix, float* scratch) {
    if (!LooksLikeMainView(self)) {
        if (self == g_mainView.load()) {
            // Diagnostic for the immersive drop-outs: the elected main view
            // still being set, but failing the test.
            float aspect = 0.0f;
            float fov = 0.0f;
            ReadFloat(self, 0x174, &aspect);
            ReadFloat(self, 0x178, &fov);
            g_rejectedAspect.store(aspect);
            g_rejectedFov.store(fov);
            g_mainRejected.fetch_add(1);
        }
        return false;
    }
    void* previous = g_mainView.exchange(self);
    if (previous != self) {
        g_mainViewSince.store(::GetTickCount64());
        g_switchedOffAtNewView.store(fov::SwitchedOff());
        float aspect = 0.0f;
        float fov = 0.0f;
        ReadFloat(self, 0x174, &aspect);
        ReadFloat(self, 0x178, &fov);
        GVR_INFO("camera: main view is now %p (aspect %.3f, vertical fov %.1f)", self, aspect,
                 fov);
        DumpObject(self);
    }
    g_mainSeen.store(::GetTickCount64());
    {
        float m11 = 0.0f;
        if (ReadFloat(self, 0x74, &m11) && m11 > 0.0f && fov::CockpitRendered(1.0f / m11)) {
            g_cockpitSeen.store(::GetTickCount64());
        }
    }
    FovExperiment(self);
    float view[16];
    if (!SafeCopyMatrix(matrix, view)) {
        return false;
    }
    TrackTravel(view, previous != self);
    ApplySeam(view, scratch);
    return true;
}

template <size_t Index>
void* __fastcall SetMatrixDetour(void* self, const float* matrix) {
    float scratch[16];
    const float* passed = matrix;
    if (Index == 0 && g_seamEnabled && OnSeamCall(self, matrix, scratch)) {
        passed = scratch;
        if (g_probeLevel > 0) {
            Record(Index, self, matrix);
            PollApplySlotKey();
        }
    } else if (g_probeLevel > 0) {
        passed = Probe(Index, self, matrix, scratch);
    }
    return g_hooks[Index].Original<SetMatrixFn>()(self, passed);
}

void* const kDetours[kProbeCount] = {
    reinterpret_cast<void*>(&SetMatrixDetour<0>),
    reinterpret_cast<void*>(&SetMatrixDetour<1>),
    reinterpret_cast<void*>(&SetMatrixDetour<2>),
    reinterpret_cast<void*>(&SetMatrixDetour<3>),
};

// Every table that dispatches to the real CPresentationCamera setters: the
// class's own and those of classes deriving from it (live objects are
// TRefCountedObjectThreadSafe<CPresentationCamera>, whose table is a copy).
// Located by RTTI so a game update does not need an RVA.
constexpr int kMaxTables = 8;
VTableHook g_extraHooks[kMaxTables][kProbeCount];

std::vector<void**> FindPresentationCameraTables() {
    const HMODULE game = ::GetModuleHandleW(nullptr);
    std::vector<const char*> names;
    const std::vector<rtti::VTable> tables =
        rtti::FindVTables(game, "CPresentationCamera@@", &names);
    const void* const* base = nullptr;
    for (size_t i = 0; i < tables.size(); ++i) {
        if (tables[i].objectOffset == 0 &&
            std::strcmp(names[i], ".?AVCPresentationCamera@@") == 0) {
            base = tables[i].table;
            GVR_INFO("camera probe: CPresentationCamera vtable +0x%X", tables[i].tableRva);
        }
    }
    std::vector<void**> result;
    if (base == nullptr) {
        GVR_WARN("camera probe: CPresentationCamera vtable not found");
        return result;
    }
    for (size_t i = 0; i < tables.size(); ++i) {
        const void* const* t = tables[i].table;
        bool same = true;
        for (size_t slot : kProbeSlots) {
            same = same && t[slot] == base[slot];
        }
        if (same) {
            GVR_INFO("camera probe: table %s +0x%X shares the setters", names[i],
                     tables[i].tableRva);
            result.push_back(const_cast<void**>(t));
        }
    }
    return result;
}

void InstallProbe(int level) {
    const std::vector<void**> tables = FindPresentationCameraTables();
    if (tables.empty()) {
        return;
    }
    g_applySlot.store(level >= 40 ? level : 0);
    int hooked = 0;
    for (size_t t = 0; t < tables.size(); ++t) {
        for (size_t i = 0; i < kProbeCount; ++i) {
            // The first table's originals serve every table: the slots hold
            // the same functions (checked above).
            VTableHook& hook = t == 0 ? g_hooks[i] : g_extraHooks[(t - 1) % kMaxTables][i];
            if (t > kMaxTables) {
                break;
            }
            hooked += hook.InstallInTable(tables[t], kProbeSlots[i], kDetours[i]) ? 1 : 0;
        }
    }
    GVR_INFO("camera probe: %d setter slots hooked in %zu tables; test pose goes to %s", hooked,
             tables.size(), g_applySlot.load() ? "the slot below" : "no slot (log only)");
    if (g_applySlot.load()) {
        GVR_INFO("camera probe: applying developer test keys to slot %d (enable Developer "
                 "keys in the Debug tab)",
                 g_applySlot.load());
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
    InstallProbe(level);
    fov::Install();
    g_active.store(g_hooks[0].installed() && g_seamEnabled);
    GVR_INFO("camera: seam %s", g_active.load() ? "installed (CPresentationCamera slot 40)"
                                                 : "NOT installed -- virtual screen only");
    if (level > 0) {
        LogCameraTables();
    }
    return 0;
}

}  // namespace

bool InstallCameraHook() {
    const vr12::Settings& settings = vr12::GetSettings();
    const int level = settings.cameraProbe.load();
    g_probeLevel = level;
    g_seamEnabled = settings.cameraSeam.load();
    if (!g_seamEnabled && level == 0) {
        GVR_WARN("camera: camera_seam = 0 -- virtual screen only");
        return false;
    }
    if (HANDLE thread = ::CreateThread(nullptr, 0, &CensusThread,
                                       reinterpret_cast<LPVOID>(static_cast<intptr_t>(level)), 0,
                                       nullptr)) {
        ::CloseHandle(thread);
    }
    return true;
}

namespace {
bool GameIsForeground() {
    DWORD pid = 0;
    ::GetWindowThreadProcessId(::GetForegroundWindow(), &pid);
    return pid == ::GetCurrentProcessId();
}
}  // namespace

// Pause: the game keeps rendering the cockpit behind its pause menu. What
// tells the two apart (docs/ENGINE-NOTES.md, Pause) is which update functions
// of the cockpit camera run. Only where that camera was not found: the main
// view's CPresentation (pointer at +0x8) holds a pointer at +0x4A8 while the
// game is paused (Steam only), but also while a finished rewind waits for
// "Resume From Here", which belongs in the headset.
constexpr size_t kPresentationOffset = 0x8;
constexpr size_t kPausedOffset = 0x4A8;
constexpr ULONGLONG kPausedAfterMs = 250;

bool GamePausedByMarker();

// The cockpit camera's own update functions (fov.h).
bool GamePausedByCameraCalls() {
    static ULONGLONG since = 0;
    static int logged = -2;
    static bool result = false;
    const int state = fov::DriverPausedState();
    if (state != logged) {
        logged = state;
        GVR_INFO("camera: cockpit camera update %s",
                 state == 1 ? "paused" : state == 0 ? "driving" : "not running");
    }
    const ULONGLONG now = ::GetTickCount64();
    // Not running at all (leaving the race from the pause menu): neither, so
    // the last answer stands.
    if (state == -1) return result;
    if (state == 0) {
        since = 0;
        return result = false;
    }
    if (since == 0) since = now;
    return result = now - since >= kPausedAfterMs;
}

bool GamePaused() {
    if (fov::Available()) return GamePausedByCameraCalls();
    return vr12::CurrentGame().edition != vr12::Edition::GamePass && GamePausedByMarker();
}

bool GamePausedByMarker() {
    const auto* view = static_cast<const uint8_t*>(g_mainView.load());
    if (view == nullptr) return false;
    const void* marker = nullptr;
    __try {
        const auto* presentation = *reinterpret_cast<const uint8_t* const*>(view + kPresentationOffset);
        if (presentation == nullptr) return false;
        marker = *reinterpret_cast<const void* const*>(presentation + kPausedOffset);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    static const void* logged = reinterpret_cast<const void*>(1);
    static int logs = 0;
    if (marker != logged && logs < 200) {
        ++logs;
        logged = marker;
        HMODULE module = nullptr;
        wchar_t name[MAX_PATH] = L"?";
        if (marker != nullptr &&
            ::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                     GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                 static_cast<LPCWSTR>(marker), &module)) {
            ::GetModuleFileNameW(module, name, MAX_PATH);
        }
        GVR_INFO("camera: pause marker %p (%ls)", marker, marker ? name : L"-");
    }
    // The field briefly holds other values during a race (12 and 49 ms seen),
    // so it has to stay set for a while.
    static ULONGLONG setSince = 0;
    const ULONGLONG now = ::GetTickCount64();
    if (marker == nullptr) {
        setSince = 0;
        return false;
    }
    if (setSince == 0) setSince = now;
    return now - setSince >= kPausedAfterMs;
}

void Tick() {
    if (!g_active.load()) {
        return;
    }
    {
        // Developer: F12 dumps the main view object (pause-state hunt).
        static bool down = false;
        const bool now = vr12::GetSettings().devKeys.load() && (::GetAsyncKeyState(VK_F12) & 0x8000);
        if (now && !down && g_mainView.load() != nullptr) {
            const auto* view = static_cast<const uint8_t*>(g_mainView.load());
            DumpObject(view);
            RawDump(view);
            fov::LogCallCounts("F12");
            for (const size_t at : {size_t{0x8}, size_t{0x2F0}}) {
                const uint8_t* owner = nullptr;
                __try {
                    owner = *reinterpret_cast<const uint8_t* const*>(view + at);
                } __except (EXCEPTION_EXECUTE_HANDLER) {
                }
                if (owner != nullptr) {
                    DumpObject(owner);
                    DumpObject(owner + 0x400);
                    DumpObject(owner + 0x800);
                    DumpObject(owner + 0xC00);
                }
            }
        }
        down = now;
    }
    // Immersive only while the cockpit camera is rendered; the garage and the
    // menus have a 3D main view too. Without the cockpit camera (not found
    // by RTTI, camera_cockpit_only = 0) any main view counts.
    const bool cockpitOnly = vr12::GetSettings().cockpitOnly.load() && fov::Available();
    const ULONGLONG seen = cockpitOnly ? g_cockpitSeen.load() : g_mainSeen.load();
    const bool live = seen != 0 && ::GetTickCount64() - seen <= kImmersiveTimeoutMs;
    const bool paused = live && vr12::GetSettings().pauseScreen.load() && GamePaused();
    // The next race's cockpit view is created and rendered while its
    // loading screen is shown (0.3-11 s, longer at high resolutions; the
    // loading picture is not in the game's UI layer, so it cannot be told
    // apart). Loading is over once the game has switched the cockpit camera
    // off (it does that before the pre-race menu), or, for a race without
    // that menu, once the car has been driven: it stands still while loading.
    constexpr float kDrivenMetres = 10.0f;
    const bool loaded = !cockpitOnly || fov::SwitchedOff() > g_switchedOffAtNewView.load() ||
                        g_viewTravel.load() >= kDrivenMetres;
    // "Restart Race" also shows a loading screen over the cockpit, switching
    // its camera off and on: every switch-off starts the wait again. Pausing
    // and rewinding do not switch it.
    static long long lastSwitchedOff = 0;
    const long long switchedOff = fov::SwitchedOff();
    const bool justSwitchedOff = std::exchange(lastSwitchedOff, switchedOff) != switchedOff;
    // Immersive only once the view has been live for kSettleMs after loading:
    // longer than kImmersiveTimeoutMs, for which the loading screen's view
    // still counts as live. Resuming from pause is immediate, because the
    // view stays live under the pause menu.
    static_assert(kSettleMs > kImmersiveTimeoutMs);
    static ULONGLONG liveSince = 0;
    const ULONGLONG now = ::GetTickCount64();
    if (!live || !loaded || (cockpitOnly && justSwitchedOff)) {
        liveSince = 0;
    } else if (liveSince == 0) {
        liveSince = now;
    }
    const bool settled = liveSince != 0 && now - liveSince >= kSettleMs;
    const ULONGLONG since = g_mainViewSince.load();
    const bool established = since != 0 && now - since >= kNewViewMs;
    const bool immersive = settled && established && !paused;
    if (immersive != g_immersive.exchange(immersive)) {
        GVR_INFO("camera: %s", immersive ? "main 3D view live -> immersive (head tracked)"
                               : paused ? "game paused -> virtual screen"
                               : cockpitOnly ? "cockpit camera not rendered -> virtual screen"
                                             : "no main 3D view -> virtual screen");
        const unsigned rejected = g_mainRejected.exchange(0);
        if (!immersive) {
            GVR_INFO("camera: last main view %p seen %llu ms ago; %u later calls failed the test "
                     "(last aspect %.3f, fov %.1f); game window %s",
                     g_mainView.load(), ::GetTickCount64() - seen, rejected,
                     g_rejectedAspect.load(), g_rejectedFov.load(),
                     GameIsForeground() ? "in front" : "NOT in front");
        }
        xr12::SetImmersive(immersive);
        if (!immersive) fov::Release();
    }
}

void RemoveCameraHook() {
    for (VTableHook& hook : g_hooks) {
        hook.Remove();
    }
    for (auto& row : g_extraHooks) {
        for (VTableHook& hook : row) {
            hook.Remove();
        }
    }
    g_active.store(false);
}

bool CameraHookActive() { return g_active.load(); }

}  // namespace fmvr::forza
