# Status: ForzaMotorsportVR

_Last updated: 2026-12-13 (headset run 8: HUD panel, seat buttons, loading screen confirmed; HUD panel defaults from the user)_

## Where things stand

| Piece | State | Proven by |
|---|---|---|
| Build, 8 unit tests | Pass | [S] |
| Proxy loads, `forzavr.log`, Present + DIRECT queue | Working | [S] log |
| Game stays up with the mod | Yes, with `input_hook = 0` (default) | [S] |
| OpenXR session | Starts on xrsim; session runs | [S] |
| Camera seam (CPresentationCamera slot 40) | **Working**: head pose moves the 3D view, all directions right | [S] screenshots + xrsim |
| Stereo eyes | Two eyes at +-3.5 cm in xrsim dumps, alternate-eye | [S] xrsim dump; depth [H] |
| Picture in a real headset | Round 1: tracking, directions, stereo, recentre OK; picture warped (FOV) | [H] |
| Immersive vs virtual screen | Immersive only while the cockpit camera renders; garage and menus flat. Pause menu on the virtual screen, a finished rewind stays in VR (0.1.4, cockpit camera update calls, ENGINE-NOTES "Pause") | [S] xrsim; [H] pending. Game DLSS motion vectors tried and rejected (DECISIONS 38) |
| Immersive drop-outs | Were menu camera changes (garage FOV 53 -> 19); not seen while driving [H] | [S] |
| FOV to match the headset | Done: cockpit widened to the headset (game caps 90.7 vertical); eye view clipped to the rendered frustum | [S] xrsim; [H] pending |
| Input blocking while menu open | Keyboard/mouse in the window procedure; pad through the game's Windows.Gaming.Input Gamepad readings (the mod asks the game's statics for the list once a second, so pads the game learned of by event are wrapped). With the block forced on, 5 s of full throttle left the car at 0 km/h | [S] xrsim; [H] pending |
| Overlay pad navigation | Fed from every XInput slot (ImGui's backend read slot 0 only). D-pad moves the focus, RB changes tab | [S] desktop |
| Streamline (DLSS) guides for AFW | Wrapped; depth and motion vectors captured with DLSS on | [S] log |
| PDAFWPlugin.dll | Copied to the game folder (`THIRD_PARTY\PureDarkAFW`, same file as GridVR's); AFW checkbox needs DLSS on | [S] file; [H] pending |
| AFW depth / motion-vector region | Fixed 2026-12-14 (headset run 9: depth never lined up). Forza tags its DLSS inputs without extents, but the picture fills only the render-size top-left part (DLSS Quality: 1920 of 2880). The mod now takes the render size from slDLSSSetOptions / slDLSSGetOptimalSettings. xrsim, modes 1 and 3: the warped eye matches the real one; before, it broke at 2/3 of the width and height | [S] xrsim eye dumps; [H] round 6: much better, objects within ~1 m of the face still a little off (tolerable) |
| Frames without a HUD under AFW | AFW warps a copy of the backbuffer instead of skipping the frame (the status flapped about once a second and AFW's history reset) | [S] xrsim: no flapping in a race |
| Vertical view centring | `centre_view = 1` (VR menu, Settings): the rendered view is pitched to the middle of the headset's vertical field of view (Quest 3: -5.5 degrees), so the gap the game cannot render (it stops at 90.7 degrees high) is split top and bottom instead of a black bar at the bottom (headset run 9, Virtual Desktop) | [S] xrsim layer poses; [H] round 6: mostly gone, tolerable |
| AFW camera base matrix | Wired 2026-12-14: the live camera seam records the pre-head camera (inverse of the slot-40 view, rows right/up/backward) and DLSS's near/far for each eye. Before this every captured depth/motion-vector set was dropped and AFW waited forever. xrsim race, DLSS Quality: "AFW: active (DLSS guides, PureDark AFW)", mode 3, eyes correct | [S] xrsim; [H] pending |
| OFXR AER frame generation | `frame_generation = ofxr_aer` (VR menu: Frame generation > OFXR AER, then restart). Loads the private OFXR-Bridge 0.4.0 layer from `OFXR` beside `dxgi.dll` (installed in the game folder), process-local, never the tray's. xrsim race: source 60 fps, fresh pairs 30 fps, provider ready, 0 errors; eyes correct at yaw 0 and 20; HUD panel layer kept; pause goes to the virtual screen and back | [S] xrsim; [H] pending |
| Render size for the headset | **Virtual window** (DECISIONS 19): the game is told its window and display are the render size (window queries, WM_SIZE, current display mode, DXGI mode list); it chooses that size itself at start-up and renders the headset's shape (xrsim: 3920x2880, 108.1 x 90.7 degrees, eye dump correct). The real window stays `window_size` wide. Size fixed per session: changes in the overlay dropdown (DECISIONS 22) apply at the next start | [S] xrsim; [H] pending |
| HUD split | **Works in xrsim.** In an immersive race the game's race HUD draws (copied views of its full-size RGBA16F target) go to a texture of the mod's; the eyes get the scene without HUD, the HUD panel (mode 1) gets the HUD with its real alpha, mode 2 hides it. Menus and pause keep the old path (virtual screen). Panel defaults 0.64 m away, 1.34 m wide, 0.06 m up (the user's run-8 values). ENGINE-NOTES "Race HUD" | [S] xrsim eye and layer dumps; [H] run 8: panel, sliders, hidden mode, pause all OK |
| Seat buttons and hotkeys | Settings tab: Forward/Back, Up/Down, Right/Left, 1 cm a step, repeat while held; Hotkeys tab: Ctrl+Up/Down, Ctrl+Right/Left, Alt+Up/Down (modifier keys only with the game in front) | [H] run 8: buttons and hotkeys move the view; the game ignores the hotkeys |
| Loading screen | The next race's cockpit is rendered behind its loading screen; immersive only after the game has switched that camera off once (0.1.4, DECISIONS 45). The 6 s age alone let 10 s loads through at 4864x4016 | [S] xrsim, both copies: load and Restart Race stay on the virtual screen; [H] 0.1.4 tested by the user in the headset |
| Log | Off in release builds unless `log = 1` (DECISIONS 26; xrsim: no file without it, written with it). Limited logs can no longer wrap (5 fps and a 9 GB log after 25 min in run 7); the log stops at 100 MB | [S] |
| Frame timing in the log | With `log = 1` and no OFXR capture running, a `timing:` line every 5 s: fps, worst frame, frames over 1.5 runtime periods, game / copy+end / wait+begin ms, the runtime's display period. xrsim Steam menus: 120.0 fps, game 4.6, copy/end 3.7, wait 0.0 ms, period 8.3 ms | [S] |
| Frame-cap diagnostics in the log (0.1.1) | With `log = 1`: what the startup settings patch did and the frame-rate target it found; the frame-rate, resolution, DLSS/FSR and ray tracing entries when the game rewrites its file; the monitor's refresh rate; a `present:` line beside each `timing:` line (time blocked in the real Present, sync interval passed). Made for a Game Pass user held at about 55 fps on a 90 Hz headset after the intro (cause open). xrsim Game Pass menus: 120 fps on a 60 Hz desktop, Present 0.3 ms, so a 60 Hz desktop alone does not cap this PC | [S] |
| Frame rate held at ~60 (0.1.2, 0.1.3) | The game's own limiter is skipped and Present allows tearing while the headset runs (DECISIONS 43, 44). xrsim, game unlocked: 120 fps in menus and race, both copies. With the game really limited to 60, 0.1.2 only reached 66-68; 0.1.3 reaches 120 in menus and race (ENGINE-NOTES, Frame limiter). Log: limiter mode, GPU delay, and stack samples when the rate stays under 75% of the headset's | [S] xrsim; [H] 0.1.2 fixed it for the reporting user (90 Hz headset, Game Pass); 0.1.4 tested by the user in the headset |
| Xbox app / Game Pass copy | Same version (1.859.7102.0) as Steam. The mod accepts its executable; restart uses the package; its own UserConfigSelections is patched as Steam's; pause comes from the cockpit camera's update calls (DECISIONS 39, 41) | [S] xrsim race: head-tracked cockpit at 108 x 90.7 degrees, six pauses to the virtual screen and back; [H] round 7c passed (VR while driving, pause on the virtual screen, sharp) |
| Installer and package | `dist` target builds `build/dist/ForzaMotorsportVR` + zip: dxgi.dll, setup, PureDark AFW once (`THIRD_PARTY/PureDarkAFW`), OFXR-Bridge layer + notices + manifest (`THIRD_PARTY/OFXR-Bridge`, no PDAFWPlugin). Setup installs to the game, keeps an existing dxgi.dll (ReShade) as `dxgi.dll.fmvr-original`, copies OFXR to `OFXR`, uninstall restores. `make-dist.bat` builds Release and the package (README included); the setup lists Steam and Game Pass copies with checkboxes, another folder, or cancel; it ships `forzavr.ini` with `log = 0`, installed only where no ini exists | [S] 2026-12-14: make-dist run; install, reinstall (user ini kept) and uninstall tested on a fake game folder; not yet run on the real game folder |

## What is deployed

`Z:\SteamLibrary\steamapps\common\Forza Motorsport\dxgi.dll` = current
build (camera seam on, probe off). The user's `forzavr.ini`, with
`screen_distance` set to 1.4 (the new default). The user's
ReShade `dxgi.dll_` is untouched. `forzavr_origin.ini` and `xrsim.log` were
written by test runs. The game's own settings now use the **Cockpit** camera
(Gameplay & HUD > Camera View), changed during the hunt. Since 2026-12-11
the mod has set the game to windowed with motion blur and ray tracing off and the frame rate unlocked
(`UserConfigSelections`; the user's previous file is kept as
`UserConfigSelections.fmvr-backup`).

## Open issues

- **Headset run 5 (2026-12-12):** pad works once the extra controller is
  unplugged (the wrong one was in use). D-pad did not move the overlay
  focus, RB changed both the tab and the game camera, pause menu huge and
  head locked, AFW not offered. Fixed [S]: the overlay reads every XInput
  slot; the game's Gamepad readings are now wrapped and blank while the
  menu is open; the pause menu goes to the virtual screen; the plugin is
  in the game folder.
- **F10 froze the game** (found 2026-12-12, likely also the earlier xrsim
  "overlay freeze"): F10 is a Windows system key; its default handling
  entered the window-menu loop on the game's window thread, which stopped
  the game's frames until another key. The mod's hotkeys no longer reach
  the default handling [S].
- **Headset run 7 (2026-12-13):** 5 fps after ~25 min: a "log the first
  8" counter in the SetGraphicsRootDescriptorTable hook wrapped after 2^31
  calls and logged every call (9.3 GB log). Fixed [S]. Loading screen
  head locked for a moment (Fujimi Kaido): fixed by the view-age rule [S].
  HUD in the head-locked corners, panel sliders without effect: the HUD
  split never ran (no HUD pass found). Split found 2026-12-13 [S]; needs
  the headset.
- **Headset run 8 (2026-12-13):** frame rate steady so far, loading
  screen not head locked, seat buttons and hotkeys work, race HUD on the
  panel, sliders work, hidden mode and pause menu OK [H]. The user's panel
  values (0.64 / 1.34 / 0.06 m) are now the defaults.
- The race HUD panel spans the game's whole picture: the corner elements
  sit at the panel's edges.
- The HUD panel texture is copied at Present on the present queue; the
  game records on three direct queues. No tearing seen in xrsim.
- The pause marker field briefly holds other values during a race (12 and
  49 ms seen); it must stay set 250 ms to count. Photo mode and replays
  not yet checked.
- Pause marker is an offset into a game object (+0x8, +0x4A8): a game
  update can move it; then the pause menu is immersive again.
- A program on this PC holds the debug-output (DBWIN) buffer and stopped
  reading: the game's own debug output then stalls it (start-up took
  140 s again on 2026-12-12). Not the mod.
- The game crashes at startup without the mod when Windows shows only a
  1920x1080 "WinDisc" display (ENGINE-NOTES, Game settings).
- FOV beyond 90.7 degrees vertical (taller headsets) is cropped: with
  the view centred, a Quest 3 (99 degrees) loses about 4 degrees at the top
  and at the bottom.
- **Headset run 9 (2026-12-14):** OFXR AER smooth, no stutter, but the
  HUD panel still flickers now and then [H]; not reproduced in xrsim (25
  samples while racing: the HUD layer present and refreshed every time).
  Seconds in which the panel drops out are now logged ("HUD panel: ...
  dropped"). AFW depth never lined up: fixed [S]. Black bar at the bottom
  (Virtual Desktop): view centring [S].
- **HUD dial "dimming" (run 9, clarified 2026-12-14): fixed [S].** Not a
  drop-out but a recurring brightness change, most visible on the
  speedometer dial. Cause: Forza records its HUD out of step with Present
  (a third of Present intervals record the HUD pass twice, others almost
  nothing), and the redirected HUD texture was cleared once per Present, so
  now and then one frame's HUD was drawn over the previous one: the
  translucent backings (dial, minimap) brightened (+4/255, alpha the same),
  about 1 frame in 170 sampled (3 of 520 xrsim dumps). Now cleared at the
  first redirected bind of each command list recording (DECISIONS 37,
  revised): one clear per HUD pass in the log; 0 of 450 dumps bright, HUD
  complete [H pending]. The full-screen-UI test (two backbuffer binds) is
  now per command list too, for the same reason; the pause menu still
  goes to the virtual screen (xrsim).
- HUD panel drop-outs (one frame, a few per minute in some xrsim races,
  none in others): cause not found yet; each drop now logs why ("HUD
  panel dropped: ...", first 40).

## Next

1. Headset run 10 (round 6) done: AFW much better (near field still a
   little off), bottom bar mostly gone, HUD dimming gone [H].
2. [H] Longer race (30 min+) to confirm the frame rate holds.
3. [S] Build `dist` and run the setup against the game folder (with the user's OK).
