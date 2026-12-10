#include "memory/dx12_camera_transform.h"

#include <windows.h>

#include <atomic>
#include <cstdint>

#include "openxr/xr_head_tracker.h"
#include "common/xr_math.h"
#include "common/util/log.h"
#include "vr12_settings.h"
#include "vr12_game.h"

namespace fmvr::mem {
namespace {

// Test inputs, for checking the camera path without a headset. Each is held,
// not toggled, and they combine.
constexpr int kLeanRightKey = VK_F1;   // head 0.3 m to the right
constexpr int kLookLeftKey = VK_F2;    // head turned 30 degrees left
constexpr int kLookUpKey = VK_F3;      // head tilted 20 degrees up
constexpr int kWideFovKey = VK_F4;     // 90 x 90 degree projection

constexpr float kLeanMetres = 0.3f;
constexpr float kLookLeftRadians = 0.5235988f;
constexpr float kLookUpRadians = 0.3490659f;

std::atomic<unsigned> g_testKeys{0};  // bit 0 lean, 1 left, 2 up, 3 wide fov

// The handler serves every camera proxy: in a race that is the main view,
// six cube-map faces around the car and one more (eight in all, one command
// each per frame). The cube faces and the extra one are created per race;
// the main view's holder is created once at startup, is already in use in
// the menus, and outlives everything else. So the main view is the oldest
// holder that is still receiving commands.
struct Seen {
    void* holder = nullptr;
    ULONGLONG firstSeen = 0;
    ULONGLONG lastSeen = 0;
    unsigned commands = 0;
};
constexpr int kMaxSeen = 32;
constexpr ULONGLONG kStaleMs = 2000;
constexpr ULONGLONG kElectIntervalMs = 500;
// The main view receives nothing during a race load (seen: 2-3 s), while the
// next race's cube faces already do. It keeps the title for this long --
// provided it has really been in use: the six cube faces created at startup
// get one command each and must not hold the title on the strength of that.
constexpr ULONGLONG kMainGraceMs = 30000;
constexpr unsigned kEstablishedCommands = 120;
// Render thread only.
Seen g_seen[kMaxSeen];
int g_seenCount = 0;
void* g_mainHolder = nullptr;
ULONGLONG g_lastElection = 0;
bool g_immersive = false;
bool g_poseWasApplied = false;
// tan(half fov) the projection hook should impose on the main view; 0 = leave
// the game's own. Set alongside the pose so both come from the same eye.
float g_tanHalfHorizontal = 0.0f;
float g_tanHalfVertical = 0.0f;

// Drops holders that have stopped receiving commands, except the current
// main view: it can go quiet during loading screens, and forgetting it would
// make it look newer than the next race's cube faces.
void Compact(ULONGLONG now) {
    int kept = 0;
    for (int i = 0; i < g_seenCount; ++i) {
        if (g_seen[i].holder == g_mainHolder || now - g_seen[i].lastSeen <= kStaleMs) {
            g_seen[kept++] = g_seen[i];
        }
    }
    g_seenCount = kept;
}

void Track(void* holder, ULONGLONG now) {
    for (int i = 0; i < g_seenCount; ++i) {
        if (g_seen[i].holder == holder) {
            g_seen[i].lastSeen = now;
            ++g_seen[i].commands;
            return;
        }
    }
    if (g_seenCount == kMaxSeen) {
        Compact(now);
        if (g_seenCount == kMaxSeen) {
            return;
        }
    }
    // Appended in arrival order, so the table stays sorted oldest-first.
    g_seen[g_seenCount++] = Seen{holder, now, now, 1};
    GVR_INFO("camera transform: new view holder %p (%d tracked)", holder, g_seenCount);
}

// "Are we driving?" The same nine views are live in the menus (which render
// the garage) and on track, so counting them says nothing. What differs is
// the secondary world view at 0x2719E5550 (the mirror, by its 0.73 x 0.125
// film): its far plane is 100 in the garage and 15000 on track. So: on track
// when any view other than the main one can see further than a kilometre.
// (The cube-map faces stop at 100-250.)
void UpdateImmersive(ULONGLONG now) {
    bool immersive = false;
    for (int i = 0; i < g_seenCount; ++i) {
        if (g_seen[i].holder == g_mainHolder || now - g_seen[i].lastSeen > 500) {
            continue;
        }
        // The holder embeds the view struct at +0x10; its far plane is at +0x30.
        const float farPlane = static_cast<const float*>(g_seen[i].holder)[(0x10 + 0x30) / 4];
        immersive |= farPlane > 1000.0f;
    }
    if (immersive != g_immersive) {
        g_immersive = immersive;
        GVR_INFO("camera transform: %s", immersive ? "on track -> immersive view"
                                                   : "off track -> virtual screen");
        xr12::SetImmersive(immersive);
    }
}

void Elect(ULONGLONG now) {
    if (now - g_lastElection < kElectIntervalMs) {
        return;
    }
    g_lastElection = now;
    UpdateImmersive(now);

    for (int i = 0; i < g_seenCount; ++i) {
        if (g_seen[i].holder == g_mainHolder && g_seen[i].commands >= kEstablishedCommands &&
            now - g_seen[i].lastSeen <= kMainGraceMs) {
            return;
        }
    }

    void* oldest = nullptr;
    for (int i = 0; i < g_seenCount; ++i) {
        if (now - g_seen[i].lastSeen <= kStaleMs) {
            oldest = g_seen[i].holder;
            break;
        }
    }
    if (oldest != nullptr && oldest != g_mainHolder) {
        GVR_INFO("camera transform: main view is now holder %p", oldest);
        g_mainHolder = oldest;
    }
}

bool IsMainView(void* holder) {
    return holder != nullptr && holder == g_mainHolder;
}

// The pose and projection for the frame being built: one eye of the headset
// when on track, with any held test input composed on top. False when there
// is nothing to apply (menus, or no headset and no key held).
bool CurrentPose(XrPosef* pose) {
    using namespace xrmath;
    const unsigned keys = g_testKeys.load(std::memory_order_relaxed);

    xr12::RenderEye eye;
    const bool tracked = g_immersive && xr12::AcquireRenderEye(&eye);
    if (tracked) {
        *pose = eye.pose;
        g_tanHalfHorizontal = eye.tanHalfHorizontal;
        g_tanHalfVertical = eye.tanHalfVertical;
    } else {
        *pose = XrPosef{{0, 0, 0, 1}, {0, 0, 0}};
        g_tanHalfHorizontal = g_tanHalfVertical = (keys & 8u) ? 1.0f : 0.0f;
        if ((keys & 7u) == 0) {
            return false;
        }
    }
    if (keys & 1u) {
        pose->position.x += kLeanMetres;
    }
    if (keys & 2u) {
        // Positive rotation about +Y turns -Z (forward) towards -X (left).
        pose->orientation =
            Multiply(pose->orientation, FromAxisAngle({0.0f, 1.0f, 0.0f}, kLookLeftRadians));
    }
    if (keys & 4u) {
        // Positive rotation about +X turns -Z (forward) towards +Y (up).
        pose->orientation =
            Multiply(pose->orientation, FromAxisAngle({1.0f, 0.0f, 0.0f}, kLookUpRadians));
    }
    return true;
}

// Composes a head (or eye) pose onto the game's camera matrix in place.
//
// The matrix rows are the camera's right, up and BACKWARD axes in world
// space (row 2 = row 0 x row 1; the camera looks down minus row 2) and its
// position -- the same axes OpenXR uses for a pose (+X right, +Y up, -Z
// forward). So a pose-space vector (x, y, z) is simply x*row0 + y*row1 +
// z*row2 in the world. Treating row 2 as "forward" instead mirrors every
// head rotation (round 20: look-left turned right, look-up looked down).
void ApplyPose(float* matrix, const XrPosef& pose) {
    using namespace xrmath;
    const float right[3] = {matrix[0], matrix[1], matrix[2]};
    const float up[3] = {matrix[4], matrix[5], matrix[6]};
    const float back[3] = {matrix[8], matrix[9], matrix[10]};

    const auto toWorld = [&](const Vec3& v, float* out) {
        for (int k = 0; k < 3; ++k) {
            out[k] = v.x * right[k] + v.y * up[k] + v.z * back[k];
        }
    };

    toWorld(Rotate(pose.orientation, Vec3{1.0f, 0.0f, 0.0f}), matrix + 0);
    toWorld(Rotate(pose.orientation, Vec3{0.0f, 1.0f, 0.0f}), matrix + 4);
    toWorld(Rotate(pose.orientation, Vec3{0.0f, 0.0f, 1.0f}), matrix + 8);

    float offset[3];
    // Game units per metre: 1 by default (assumed, not measured), adjustable
    // from the overlay. It scales eye separation along with head movement.
    // The seat offset moves the whole driving position (overlay: "Set centre").
    const vr12::Settings& settings = vr12::GetSettings();
    const float scale = settings.unitsPerMetre.load();
    toWorld(Vec3{(pose.position.x + settings.seatX.load()) * scale,
                 (pose.position.y + settings.seatY.load()) * scale,
                 (pose.position.z + settings.seatZ.load()) * scale},
            offset);
    for (int k = 0; k < 3; ++k) {
        matrix[12 + k] += offset[k];
    }
}

}  // namespace

void OnCameraTransform(float* matrix, void* viewHolder) {
    if (matrix == nullptr) {
        return;
    }
    const ULONGLONG now = ::GetTickCount64();
    Track(viewHolder, now);
    Elect(now);

    if (!IsMainView(viewHolder)) {
        return;
    }
    XrPosef pose;
    const bool apply = CurrentPose(&pose);
    if (apply) {
        if (vr12::CurrentGame().steamAppId == 2440510 &&
            vr12::GetSettings().afwEnabled.load() && !g_testKeys.load()) {
            xr12::SetRenderCameraBase(matrix);
            // Projection can precede transform in the command stream. The
            // holder already contains those parameters at view +0x10.
            const auto* view = static_cast<const float*>(viewHolder);
            xr12::SetRenderClipPlanes(view[(0x10 + 0x2C) / 4], view[(0x10 + 0x30) / 4]);
        }
        ApplyPose(matrix, pose);
    }
    if (apply != g_poseWasApplied) {
        g_poseWasApplied = apply;
        GVR_INFO("camera transform: head pose %s", apply ? "being applied to the main view"
                                                          : "not being applied");
    }
}

void OnCameraProjection(float* params, void* viewHolder) {
    if (params == nullptr || !IsMainView(viewHolder) || g_tanHalfHorizontal <= 0.0f ||
        g_tanHalfVertical <= 0.0f) {
        return;
    }
    // The parameters describe a physical camera: +0x34 / +0x38 are the film
    // width / height, +0x44 the focal length and +0x50 an offset subtracted
    // from it, so tan(half fov) = 0.5 * film / (focal - offset). (Observed:
    // focal 1, offset 0, and the resulting projection matrix agrees.) Resize
    // the film to get the field of view we want.
    const float distance = params[0x44 / 4] - params[0x50 / 4];
    xr12::SetRenderClipPlanes(params[0x2C / 4], params[0x30 / 4]);
    if (distance > 1e-4f) {
        params[0x34 / 4] = 2.0f * g_tanHalfHorizontal * distance;
        params[0x38 / 4] = 2.0f * g_tanHalfVertical * distance;
    }
}

void PollCameraTransformTestKey() {
    // Developer keys: only when switched on in the overlay's Debug tab.
    const bool enabled = vr12::GetSettings().devKeys.load();
    const auto down = [enabled](int key) {
        return enabled && (::GetAsyncKeyState(key) & 0x8000) != 0;
    };
    const unsigned keys = (down(kLeanRightKey) ? 1u : 0u) | (down(kLookLeftKey) ? 2u : 0u) |
                          (down(kLookUpKey) ? 4u : 0u) | (down(kWideFovKey) ? 8u : 0u);
    const unsigned was = g_testKeys.exchange(keys, std::memory_order_relaxed);
    if (keys != was) {
        GVR_INFO("camera test input: lean right %s (F6), look left %s (F7), look up %s (F8), "
                 "90-degree fov %s (F9)",
                 (keys & 1u) ? "ON" : "off", (keys & 2u) ? "ON" : "off", (keys & 4u) ? "ON" : "off",
                 (keys & 8u) ? "ON" : "off");
    }

    // Home (recentre) and End (set centre) are handled by the overlay, which
    // walks the user through setting the centre: ui/overlay12.cpp.
}

unsigned CameraTestKeys() { return g_testKeys.load(std::memory_order_relaxed); }

}  // namespace fmvr::mem
