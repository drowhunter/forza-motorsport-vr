#pragma once

#include <openxr/openxr.h>
#include <cstdint>

struct ID3D12Device;
struct ID3D12CommandQueue;
struct ID3D12CommandList;
struct IDXGISwapChain;

namespace fmvr::xr12 {

// The OpenXR side of the GRID Legends (D3D12) build: eye poses in, the game's
// picture out.
//
// Owns an OpenXR session bound to the game's device and queue. A background
// thread creates it and handles its events; the frame loop runs from the
// game's Present (OnPresent), which also paces the game to the headset.
//
// Presentation paths, chosen by SetImmersive and render settings:
//
// - Virtual screen (menus): each frame is copied to a quad floating in front
//   of the recentred head position. The game's camera is not touched.
// - Immersive (on track): alternate-eye stereo. The game renders one view
//   per frame, so each frame is rendered for one eye -- left, right, left...
//   -- with that eye's pose and the headset's field of view, and copied to
//   that eye's swapchain. The projection layer always carries both eyes: the
//   fresh one and the other eye's previous frame, each with the pose it was
//   rendered at, and the runtime reprojects. Each eye therefore updates at
//   half the frame rate.
// - Immersive, mono (render_mode = 1): every frame is rendered once from
//   between the eyes, wide enough for both, and shown to both eyes. No stereo
//   depth, but full frame rate and no alternate-eye shimmer.
// - OFXR AER (frame_generation = ofxr_aer, alternate-eye only): retain an
//   open XR frame across fresh L/R game renders and submit only complete
//   pairs, with each eye's actual render pose/FOV. The private OFXR-Bridge
//   0.4 layer's AER frame generation shows both eyes at one moment. Menus and
//   center guidance bypass generation. AFW is off in this mode.
//
// Start is cheap and returns immediately; failures end up in forzavr.log.
// If no headset is available it keeps retrying, so the headset can be
// connected after the game has started.
void StartHeadTracker(ID3D12Device* device, ID3D12CommandQueue* queue);
void StopHeadTracker();

// Call from the Present hook, before the real Present. Does nothing until the
// session is running.
void OnPresent(IDXGISwapChain* swapChain);

// Call after the real Present, with how long it blocked and the sync interval
// it was given. For the timing lines in the log.
void OnPresented(double blockedMs, unsigned syncInterval);

void SetImmersive(bool immersive);

// What the game should render next, in immersive mode.
struct RenderEye {
    int eye = 0;  // 0 left, 1 right
    // The eye relative to the head's position and heading at the last
    // recentre: +X right, +Y up, -Z forward, metres.
    XrPosef pose{{0, 0, 0, 1}, {0, 0, 0}};
    // A symmetric frustum that covers the eye's real, asymmetric one.
    float tanHalfHorizontal = 0.0f;
    float tanHalfVertical = 0.0f;
};

// Called by the camera hook when it is about to apply an eye to the frame
// being built. Also records that this is what the frame was rendered with, so
// the next Present files it under the right eye and pose. False when there
// is nothing fresh to render for (no headset, session not running).
bool AcquireRenderEye(RenderEye* eye);
// The frustum the game actually rendered the acquired eye with, when it is
// not the one asked for (Forza renders its own field of view). The eye's
// submitted field of view is clipped to it and the crop computed from it, so
// the picture is never stretched.
void SetRenderedTangents(float tanHalfHorizontal, float tanHalfVertical);
void SetRenderCameraBase(const float* matrix);
void SetRenderClipPlanes(float nearPlane, float farPlane);
void SealAfwFrame();
void AfwCommandListsSubmitted(ID3D12CommandQueue* queue, unsigned count,
                              ID3D12CommandList* const* lists);
const char* AfwStatus();

// "Set centre": makes the head's current position the driving position. The
// head's offset from the recentre origin is added to the seat offset in the
// settings and the origin moves to the head, so the view does not jump.
// Position only: the heading is left alone (that is what Recentre is for).
// False if there is no tracked pose.
bool SetSeatFromHead();

// Debug: saves the current 3D view as forzavr_mark_HHMMSS.bmp next to the DLL
// at the next Present and logs a one-frame draw survey.
void RequestMark();

// True while the HUD should be lifted out of the frame: on track, headset
// running, and the HUD mode is "panel" or "hidden".
bool WantHudSplit();
// The headset is in use: watch the game's UI layer (full-screen UI test).
bool WantUiWatch();

// For the overlay's performance readout. Times are smoothed milliseconds.
struct Stats {
    bool sessionRunning = false;
    bool immersive = false;
    bool mono = false;
    const char* ofxrStatus = "off";
    bool ofxrPairing = false;
    bool ofxrReady = false;  // provider status, not a generated-frame count
    bool ofxrPending = false;
    std::uint64_t ofxrPairs = 0;
    std::uint64_t ofxrResets = 0;
    float pairMs = 0.0f;
    unsigned width = 0;   // the game's backbuffer
    unsigned height = 0;
    float frameMs = 0.0f;       // Present to Present
    float worstFrameMs = 0.0f;  // longest of the last 120 frames
    float gameMs = 0.0f;        // the game's share: everything outside our Present work
    float waitMs = 0.0f;        // blocked in xrWaitFrame (headset pacing)
    float submitMs = 0.0f;      // copy + xrEndFrame
    float fovHorizontalDegrees = 0.0f;  // as rendered on track
    float fovVerticalDegrees = 0.0f;
};
Stats GetStats();

// Makes the head's current position and yaw the new origin/forward. Also
// done automatically on the first tracked pose. Safe from any thread.
void RecenterHead();

}  // namespace fmvr::xr12
