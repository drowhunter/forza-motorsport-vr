#pragma once

#include <atomic>

namespace fmvr::vr12 {

// User-adjustable settings for ForzaMotorsportVR. Edited live
// from the in-game overlay (ui/overlay12.h) and read from the render and
// present threads, hence the atomics. Stored in forzavr.ini next to the DLL.
struct Settings {
    // Game units per real metre. Scales head movement and eye separation:
    // above 1 the world looks smaller, below 1 larger.
    std::atomic<float> unitsPerMetre{1.0f};
    // Multiplies the field of view rendered and shown on track. 1 covers the
    // headset exactly; below 1 trades black edges for sharper pixels.
    std::atomic<float> fovScale{1.0f};
    // Pitch the rendered view to the middle of the headset's vertical field
    // of view (most headsets see further down than up); the game's symmetric,
    // height-capped frustum then leaves the uncovered part at both the top and
    // the bottom instead of a black bar at the bottom. Live.
    std::atomic<bool> centreView{true};
    // Where the driver's head belongs, relative to the game's own cockpit
    // camera: metres right / up / back. Set from the overlay's "Set centre".
    std::atomic<float> seatX{0.0f};
    std::atomic<float> seatY{0.0f};
    std::atomic<float> seatZ{0.0f};
    // Recentre automatically on the first tracked pose after the game starts.
    // Off: restore the previously saved recenter origin.
    std::atomic<bool> recentreOnStart{true};
    // What surrounds the menu / virtual screen in the headset, as 0xRRGGBB.
    // Black by default. Virtual Desktop can turn a chosen colour into
    // passthrough, for a mixed-reality look.
    std::atomic<unsigned> backgroundColour{0x000000};
    // Whether that colour is used at all. Off: the background is black and
    // the chosen colour is kept for later.
    std::atomic<bool> mixedReality{false};
    // The menu screen.
    std::atomic<float> screenDistance{1.9f};  // metres ahead of the recentre origin
    std::atomic<float> screenWidth{3.0f};     // metres
    std::atomic<bool> showStats{false};
    // Show the 3D view in the desktop window while on track (default on). Off: with the HUD
    // lifted out, the desktop window shows only the HUD on black.
    std::atomic<bool> mirrorDesktop{true};
    // Keep the game running (not paused, not minimised) when its window loses
    // focus. Takes effect at the next start.
    std::atomic<bool> runUnfocused{true};
    // Side of the desktop window's client area, in pixels, when a square
    // render resolution is set (the render itself is unaffected); 0 leaves the
    // window to the game.
    std::atomic<int> windowSize{1280};
    // Hotkeys, as Windows virtual-key codes; 0 = not bound. Rebound from the
    // overlay's Hotkeys tab.
    std::atomic<int> keyMenu{0x73};         // F4 (F10 is OFXR's menu key)
    std::atomic<int> keyRecentre{0x74};     // F5
    std::atomic<int> keySetCentre{0x75};    // F6 (home position)
    std::atomic<int> keyResetCentre{0x76};  // F7
    std::atomic<int> keyToggleHud{0x77};    // F8
    std::atomic<int> keyPicture{0x78};      // F9: "Save a picture of the 3D view"
    // Seat (driving position) steps. A key code may carry modifiers:
    // + 0x100 Ctrl, + 0x200 Alt, + 0x400 Shift.
    std::atomic<int> keySeatUp{0x126};       // Ctrl+Up
    std::atomic<int> keySeatDown{0x128};     // Ctrl+Down
    std::atomic<int> keySeatRight{0x127};    // Ctrl+Right
    std::atomic<int> keySeatLeft{0x125};     // Ctrl+Left
    std::atomic<int> keySeatForward{0x226};  // Alt+Up
    std::atomic<int> keySeatBack{0x228};     // Alt+Down
    // Pressing both thumbsticks in also opens the menu.
    std::atomic<bool> padOpensMenu{true};
    // The left thumbstick pressed in and let go recentres; held in for one
    // seconds it is Set centre, and letting go then recentres.
    std::atomic<bool> padHoldCentres{true};
    // The right thumbstick held in on its own for a second shows or hides the
    // race HUD.
    std::atomic<bool> padHoldTogglesHud{false};
    // While the menu is open, keep controller, keyboard and mouse input from
    // reaching the game.
    std::atomic<bool> blockInput{true};
    // Developer keys (F1-F4 test poses, F11 frame survey). Off by default so
    // they cannot clash with anything.
    std::atomic<bool> devKeys{false};
    // forzavr.log (`log = 1`). Off by default in release builds, on in
    // debug builds.
#ifdef NDEBUG
    std::atomic<bool> logEnabled{false};
#else
    std::atomic<bool> logEnabled{true};
#endif
    // Camera seam probe (hooks/forza_camera_hook.cpp), read at start-up only.
    // 0: off. 1: hook the CPresentationCamera matrix setters and log what
    // they receive. 40-45: also apply the held developer test pose to the
    // matrix passed to that vtable slot, to prove the seam by its effect.
    std::atomic<int> cameraProbe{0};
    // Head pose composed into the main view (CPresentationCamera slot 40).
    std::atomic<bool> cameraSeam{true};
    // Widen the cockpit camera's field of view to the headset's (hooks/forza_fov.h).
    std::atomic<bool> matchFov{true};
    // Head tracking only while the cockpit camera is rendered (not garage / menus).
    std::atomic<bool> cockpitOnly{true};
    // pause_screen (read only): the pause menu goes to the virtual screen
    // instead of the head-tracked view.
    std::atomic<bool> pauseScreen{true};
    // Wrap the game's Streamline (DLSS) calls for AFW (read at start-up).
    std::atomic<bool> dlssGuides{true};
    // Bisection switches for start-up problems (read at start-up): skip the
    // OpenXR session / the per-frame overlay and HUD diagnostics.
    std::atomic<bool> startXr{true};
    std::atomic<bool> frameDiagnostics{true};
    // Inline patch of xinput1_4!XInputGetState for input blocking. Off: the
    // game exits within seconds of it (docs/ENGINE-NOTES.md, "Tamper checks").
    std::atomic<bool> inputHook{false};
    // Test only (pad_block_test, not saved): the game's controllers read as
    // idle all the time, to prove the block in xrsim.
    std::atomic<bool> padBlockTest{false};
    // Substitute the render size in the swapchain's ResizeBuffers.
    std::atomic<bool> resizeHook{false};
    // Report the render size as the monitor's size to the game.
    std::atomic<bool> monitorSpoof{true};
    // Which monitor queries are answered (bisection): 1 GetSystemMetrics,
    // 2 GetMonitorInfo, 4 EnumDisplaySettings, 8 DXGI output description,
    // 16 DXGI mode lists, 32 EnumDisplayMonitors.
    std::atomic<int> monitorSpoofMask{20};
    // Tell the game its window is the render size; the real window stays
    // desktop-sized (hooks/window_spoof.h). Read at start-up.
    std::atomic<bool> virtualWindow{true};
    // Silence the game's OutputDebugString (stalls with a stuck listener).
    std::atomic<bool> muteDebugOutput{true};
    // Multiplies the overlay's size (which already follows the resolution).
    std::atomic<float> menuScale{1.0f};
    // Render height in pixels; 0 leaves the game's own setting alone. The
    // game is set to windowed in its config (next start) and its window is
    // resized to this height and a width that covers the headset's field of
    // view (overlay12.cpp, RenderWidthFor): Forza renders at its window size.
    std::atomic<int> renderSize{2880};
    // The headset's field of view (degrees, both eyes), remembered so the
    // render size is known when the game first measures its monitor, before
    // the OpenXR session reports it. 0 until a headset has been seen.
    std::atomic<float> headsetFovH{0.0f};
    std::atomic<float> headsetFovV{0.0f};
    // 0: alternate-eye stereo. 1: one centre view per frame shown to both eyes.
    std::atomic<int> renderMode{0};
    // Frame generation, one of FrameGeneration below. Saved as
    // frame_generation = off | afw | ofxr_aer. AFW (PureDark) needs DLSS on and
    // can change while playing; OFXR AER picks the OpenXR layer at
    // xrCreateInstance, so entering or leaving it takes a game restart.
    std::atomic<int> frameGeneration{0};
    // Derived from frameGeneration (SetFrameGeneration). afwEnabled is the
    // live AFW switch, which the head tracker also clears when AFW fails.
    std::atomic<bool> afwEnabled{false};
    // What the AFW plugin makes the other eye from. 1: this frame's rendered
    // eye only (cross-eye warp). 2: that eye's own previous frame only.
    // 3: both (the plugin's default).
    std::atomic<int> afwMode{3};
    // AFW's depth near plane in game units. 0: the one the game gives DLSS
    // (0.1 in a race, which is also the near plane of the main view's
    // reverse-depth projection: the right value). Kept as a manual override.
    std::atomic<float> afwNear{0.0f};
    // OFXR AER was selected when this process started: the private layer is
    // loaded and the head tracker submits fresh left/right pairs. Startup-only.
    std::atomic<bool> ofxrEnabled{false};
    std::atomic<bool> ofxrDiagnostics{false};
    // Present with DXGI_PRESENT_ALLOW_TEARING while the headset runs. Without
    // it the monitor holds one of the game's two backbuffers and a 60 Hz
    // desktop caps the game at 60 even with vsync off (docs/DECISIONS.md 43).
    std::atomic<bool> presentTearing{true};
    // Skip the game's own frame limiter while the headset runs (DECISIONS 44).
    std::atomic<bool> uncapFrameRate{true};
    // AER generator settings written to the private OFXR profile at start.
    std::atomic<int> ofxrBackend{0};  // 0 FidelityFX, 1 NVIDIA optical flow
    std::atomic<int> ofxrScale{2};    // flow input scale: 0 100%, 1 75%, 2 50%, 3 25%

    // The game's HUD on track. 0: left where the game draws it, in the corners
    // of the view. 1: lifted out of the picture and shown on a panel fixed in
    // the cockpit. 2: hidden.
    std::atomic<int> hudMode{1};
    // The mode (0 or 1) the show / hide key goes back to from hidden.
    std::atomic<int> hudShownMode{1};
    std::atomic<float> hudDistance{0.64f}; // metres ahead of the recentre origin
    std::atomic<float> hudWidth{1.34f};    // metres
    std::atomic<float> hudHeight{0.06f};   // metres above the recentre origin
};

enum FrameGeneration : int { kFrameGenOff = 0, kFrameGenAfw = 1, kFrameGenOfxrAer = 2 };

// "off", "afw" or "ofxr_aer"; nullptr for anything else.
const char* FrameGenerationName(int mode);
// AFW needs PureDark's plugin and this game (Forza Motorsport, DLSS guides).
bool AfwSupportedGame();
// Selects a frame-generation mode from the overlay or a settings file. AFW on
// another game falls back to off. afwEnabled follows at once unless this
// process started in OFXR AER mode (AFW and AER never run together).
void SetFrameGeneration(int mode);

Settings& GetSettings();
void LoadSettings();
bool SaveSettings();

}  // namespace fmvr::vr12
