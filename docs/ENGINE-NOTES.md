# Engine notes: Forza Motorsport (ForzaTech, 2023)

Measured facts only, each with how it was verified. [S] = without headset.

## Executable

- `forza_steamworks_release_final.exe`, Steam build 18920732, v1.859.7102.0
  (same hash as the earlier attempt's pinned build). [S] hash
- DX12 with the Agility SDK (`d3d12core.dll` in the folder). Imports
  `d3d12.dll` by ordinal 101 plus two names, `dxgi.dll` `CreateDXGIFactory1/2`.
  Non-standard `.xbld` section (GDK). [S] pefile
- Streamline 2.2.1 (`sl.interposer.dll` and friends, 2.2.1.0), loaded at run
  time; the exe imports `GetProcAddress` / `LoadLibrary*` from KERNEL32. [S]
- Some code bodies are encrypted on disk (incoherent disassembly), e.g. real
  CPresentationCamera slots 41 and 45 and every CPresentationCameraDeferred
  body. [S] capstone
- A `dxgi.dll` proxy loads in this game (the user's ReShade, and the earlier
  attempt's proxy). [from earlier attempt's logs, not re-measured]
- Cheat Engine and RenderDoc each made the game exit. [earlier attempt]

## Camera (static census)

RTTI census (`build/camera_census.txt`, `tools/rtti_census`), RVAs:

| Class | vtable RVA | object offset |
|---|---|---|
| CPresentationCamera | +0x0469DEE8 | 0 |
| CPresentationCameraDeferred | +0x046A2958 | 0 |
| CPresentationCameraDeferred (IPresentationCamera) | +0x046A2980 | 0x10 |
| Camera::CCamCockpit | +0x03D51D48 | 0 |
| Camera::CCamDriver | +0x03D52BA8 | 0 |
| Camera::ICamera | +0x03D11B28 | 0 |
| CPresentationView | +0x0469C0B8 | 0 |
| TrackPresentation11 | +0x046BCA78 | 0 |

- CPresentationCameraDeferred records commands as `CParams1IPresentationCamera<Name>`
  objects (size 0x50, vtable with only a destructor): SetViewTransform,
  SetViewTransformAndReframe, SetProjectionTransform,
  SetReverseDepthProjectionTransform, SetCameraTransform,
  SetCameraTransformFromView, SetFOV, SetZClip, ... [S] RTTI names
- The real CPresentationCamera table has 75 slots; the deferred interface table
  has 72 and lines up with it slot for slot. [S]
- Matrix setters / getters (rcx = camera, rdx = 4x4 float matrix): [S] disassembly

| Slot | RVA | Does | Guess from command order |
|---|---|---|---|
| 40 | +0x1033660 | copy to +0x20..0x5F, byte +0x2E0 = 1 | SetViewTransform |
| 41 | +0x1033740 | encrypted on disk | SetViewTransformAndReframe |
| 42 | +0x1030F70 | copy to +0x60 | SetProjectionTransform |
| 43 | +0x10316D0 | copy to +0xA0 | SetReverseDepthProjectionTransform |
| 44 | +0x102BF50 | copy to +0xE0 | SetCameraTransform |
| 45 | +0x102C030 | encrypted on disk | SetCameraTransformFromView |
| 46-49 | +0x1020750, +0x101FD20, +0x1020130, +0x101E7C0 | read +0x20 / +0x60 / +0xA0 / +0xE0 | getters |

- Matrix convention (row / column vectors, handedness, units) unknown.
- The earlier attempt saw cockpit look work natively for the front ±90°, then
  switch to a camera without the cockpit.

## Camera seam (proven at run time, 2026-12-10)

- Live camera objects use the table of
  `TRefCountedObjectThreadSafe<CPresentationCamera>` (+0x45CD808), not the
  base class's (+0x469DEE8): hooking only the base table caught no calls.
  Both tables hold the same functions in slots 40-44. [S] probe log
- Slot 40 receives a **world-to-view matrix**, slot 44 the camera-to-world
  matrix (its inverse), slot 42 the projection. Row vectors, translation in
  row 3, metres. [S] logged matrices are exact inverses
- **Slot 40 is the seam.** Composing a test pose into the matrix passed to
  slot 40 moved the picture (screenshot difference 40.6 against 0.5 noise,
  back to 1.5 on release); slot 44 did nothing (1.0). [S] screenshot diff
- The view frame is **left-handed, camera looking down +Z**. A right-handed
  yaw / pitch applied unchanged came out mirrored (look-left turned right,
  look-up looked down) while +X lean was right. Mirroring the OpenXR pose in
  Z (q -> (-x, -y, z, w), p -> (x, y, -z)) gives the right directions for
  F1/F2/F3 and for the xrsim head (yaw 30, pitch 20, lean 0.15 m). [S]
- The main view is told apart by fields of the camera object: `+0x174` aspect
  ratio, `+0x178` vertical FOV in degrees; near / far at `+0x130` / `+0x134`
  (0.1 / 65504, reverse-Z projection at `+0x60`). Cockpit main view 1.778 /
  72; rear-view mirror 3.0 / 15; reflection cube faces 1.0 / 90; shadow views
  orthographic. [S] object dumps (Delete key)
- The **same object** is the main view in the menus and in the race (garage
  camera 1.778 / 53). Owner at `+0x008` is the one `CPresentation`; `+0x2F0`
  points at a `CarPresentation` in both. No race / menu flag found yet. [S]
- Writing `+0x178`, or the projection blocks `+0x60` / `+0xA0`, does not
  change the picture: they are outputs. [S] screenshot diff
- The main view's slot 40 runs once per frame (60/s at 60 fps). [S]
- Cockpit look of the game itself is not used.

## Tamper checks

- An inline patch at the start of `xinput1_4!XInputGetState` (the overlay's
  input blocking, from GridLegendsVR) makes the game exit silently about 8 s
  after its swapchain is created: no dump, no event-log entry, no DLL detach
  (so TerminateProcess or fail-fast). Without that one patch, the vtable
  patches (DXGI, D3D12 command lists, CPresentationCamera) and the IAT
  redirect of `GetProcAddress` run for many minutes. [S] bisection with
  `input_hook`, `start_xr`, `frame_diagnostics`, `dlss_guides`
- Without the mod the game reaches the title screen and stays. [S]

## Automation

- Menus take the keyboard with scan codes; the race takes the virtual pad
  once it has been used (keyboard then ignored). Route: `tools/automation`.
- Windows Firewall asks about the game on first launch; leave it to the user.

## Field of view (2026-12-11)

- The cockpit renders a symmetric frustum: vertical = Cockpit Camera FOV
  slider + 7 degrees (slider 65 -> 72.0, 60 -> 67.0), horizontal from 16:9.
  [S] projection read at slot 40
- `Camera::CCamDriver` (the cockpit camera, RTTI) `+0x230` = the slider's
  value in radians. Not rewritten by the game; one write sticks and the next
  frame renders it + 7 degrees (1.4 rad -> 87.2 degrees). [S] in-process value
  hunt (`dev_hunt`), screenshot
- `CCamDriver +0x180` = this frame's value (setting + 7 degrees), recomputed
  every frame (flips between the two within each frame). `ForzaMultiCam
  +0x340` is a per-frame copy of it. Poking either in a tight loop widens the
  picture; a single write is overwritten. [S]
- The game caps the rendered vertical FOV at about 90.7 degrees, whatever the
  setting. [S] base 103 degrees -> renders 90.7
- The Cockpit Camera FOV slider tops out at 65 (72 rendered).
- Other copies of the FOV in degrees (camera position, fov, 1.778, 0.1,
  65504 structs) are outputs: poking them does nothing. [S]
- `CCamDriver` is live only on track: its value matches the rendered
  projection exactly when the cockpit is drawn. The garage / menu cameras use
  the same CPresentationCamera but no CCamDriver. [S] log of the switching
- The pause menu keeps rendering the cockpit behind it. [S]

## Headset run 1 (LucidXR, 2026-12-11)

- Eye FOV: left -51.2 right 43.2 up 45 down -45 degrees (both eyes mirrored).
- The crop assumed the game rendered the headset's 90 degrees vertical; it
  rendered 72: picture stretched 1.38x, "warped / rotates when looking
  around". Fixed by clipping the eye's FOV to the rendered frustum and then
  widening the game's FOV. [H] reported, [S] cause from the log

## Game settings (2026-12-11)

- [S] Graphics settings are plain XML in
  `%LOCALAPPDATA%\Microsoft.ForzaMotorsport\User_SteamLocalStorageDirectory\ConnectedStorage\ForzaUserConfigSelections\UserConfigSelections`
  (read with a text viewer). `<settings>` holds `<Fullscreen value="1"/>`
  etc.; `<selections>` holds `<option id="IDS_..._Label" value="..."/>`:
  `IDS_Resolution_Label` = "1920x1080", `IDS_TAA_Label` = IDS_On,
  `IDS_DLSSMode_Label` = IDS_DLSS_Off, `IDS_ResolutionScale_Label`,
  `IDS_MotionBlurQuality_Label` / `IDS_MotionBlurInCockpit_Label` = IDS_Dynamic.
- [S] The user's settings during headset run 1: 1920x1080, DLSS off, TAA on.
  With the eye using ~60% of the width, the headset got ~1150 x 1080 pixels
  over 94 x 90 degrees (about 12 pixels per degree; the panel shows ~25):
  the likely main cause of the aliasing reported in run 1.
- [S] Windowed (`<Fullscreen value="0"/>`) the Display tab shows
  Resolution = "Native window resolution" and the game renders at the
  window's client size; a "2880x2880" resolution entry is kept in the file
  but ignored (swapchain stayed 2560x1440). Resizing the window to
  2880x2880 / 3920x2880 (larger than the 2560x1440 monitor, with
  WM_GETMINMAXINFO raised) made the game resize its swapchain to match
  (log "headset swapchain 2: 3920x2880"). The game resets its window once
  at ~32 s after start; the mod resizes it again.
- [S] At 3920x2880 in a race the game renders 108.1 x 90.7 degrees; the
  xrsim eye (108 x 110 asked) is filled across its width (eye dump
  2026-12-11), each eye using 3150x2814 of the render.
- [S] 2026-12-11 morning: with Windows showing a single 1920x1080 display
  ("WinDisc"), the game crashed at startup at exe+0x95A216 **without the
  mod** too (its own `%LOCALAPPDATA%\Temp.scratch\CrashReport.xml`). It
  started normally again once the usual monitors were back.
- [S] 2026-12-11: every mod log line took exactly 10 s (log timestamps
  0.000, 10.009, 20.011 ...), stalling the game's start. Cause: the log
  also went to `OutputDebugStringA`, which waits up to 10 s per call for a
  DBWIN listener that has stopped reading (some process on this PC holds
  the DBWIN buffer). The log now calls it only under a debugger; the next
  start logged normally.
- [S] 2026-12-11 16:20: the stall was back (Streamline at 108 s instead of
  3 s, swapchain at 131 s, window "Not Responding"), between two runs 5
  minutes apart where the first was normal. Holder still unknown.
- [S] Headset run 2 (LucidXR, single 5120x1440 monitor at 0,0): the game's
  swapchain went 2560x1440 -> 5120x1440 at 30.5 s; the mod's resizes at
  30.5, 36.5 and 38.6 s were each undone by the game, which kept
  rendering 5120x1440 (aspect 3.56). No main view passed the aspect test,
  so the race stayed on the virtual screen.
- [S] With the game's resizes bent to the render size in
  WM_WINDOWPOSCHANGING, the window stayed 3920x2880 but the swapchain
  stayed 2560x1440 for the whole race: the game resizes its swapchain only
  after a real window size change.
- [S] Putting the size back after the game's own WM_SIZE works: xrsim run
  2026-12-11 17:10, WM_SIZE 2560x1440 at 31.985 s, mod's 3920x2880 at
  31.990 s, "headset swapchain 2: 3920x2880" at 32.766 s.

- [S] Headset run 3 (2026-12-12 00:44, LucidXR, render_size 4440 then
  4848 from the ppd slider): the swapchain stayed **5120x1440** all session.
  The game reset its window to the monitor (WM_SIZE 5120x1440 / 5120x1417)
  at 29.9, 30.6, 35.7, 37.4 and 78.6 s; its swapchain followed its own
  size each time and never the mod's put-back (5528x4440, 6040x4848). In
  the race it rendered 148.6 x 90.0 degrees (aspect 3.56) at 1440 pixels
  high: the "low resolution, soft" picture the user reported at "45 ppd".
- [S] xrsim, render_size 4320 (5872x4320): the swapchain followed the
  put-back once (32.3 s) and then went back to 5120x1440 at the next game
  reset (36.9 s) for good. Not a size limit.
- [S] 2026-12-12, xrsim, one monitor reported at a time (monitor_spoof_mask):
  GetSystemMetrics, GetMonitorInfo, EnumDisplayMonitors, DXGI
  GetDesc/GetDesc1 and an extra EnumDisplaySettings mode each left the
  game choosing 5120x1440 (ResizeBuffers 5120x1440 at ~29.5 s, window
  5136x1479). Reporting the current display mode (EnumDisplaySettings
  ENUM_CURRENT_SETTINGS) alone: the game stops at 1.8 s, one core busy, no
  swapchain. Current mode plus the largest IDXGIOutput::GetDisplayModeList
  entry (format 29, 69 modes, largest 6826x1920) replaced: the game asks
  ResizeBuffers(3592x2880) and sizes its window 3608x2919 itself. With the
  headset's FOV, 3920x2880: the race renders 108.1 x 90.7 degrees and the
  eye dump is correct.
- [S] The game reads its window size rarely (GetClientRect 15 and
  GetWindowRect 4 times in the first minute) and centres its window on
  the display it believes in.
- [S] The game never calls the vtable slots hooked for WGI readings
  (Gamepad 8, RawGameController 13) although the virtual pad drives the car.
- [S] Substituting the size in IDXGISwapChain::ResizeBuffers
  (`resize_hook = 1`) gives a 5872x4320 swapchain, but the game still
  renders with the aspect of the size it chose for its window: 149 x 90.7
  degrees into 5872x4320, so each eye got 1806x4221 pixels of the render
  (about 17 pixels per degree across). The aspect of the 3D view comes
  from the game's own window size, not from the swapchain.
- [S] Reporting the render size as the monitor (`monitor_spoof = 1`:
  GetMonitorInfoW, EnumDisplaySettingsW current mode, GetSystemMetrics
  screen size, all called by the exe from 0.4 s on) made the game create
  a **7680x4320** swapchain and size its window to 5126x2872 client: it
  does not simply take the reported size. Not finished (the run stalled).
- [S] 2026-12-12 01:40: OutputDebugStringW from a plain Python process
  took 13.4 s, so the debug-output stall is system wide, not the game's.
  The mod now silences the exe's own OutputDebugStringA/W (import table)
  unless a debugger is attached; that run still stalled 106 s before
  Streamline loaded, so other modules' debug output is affected too.

## Input (2026-12-11)

- [S] Controller: `Windows.Gaming.Input.Gamepad`, `.RacingWheel` and
  `.RawGameController` appear as UTF-16 strings in the exe;
  `RoGetActivationFactory` as a string (resolved at run time). No
  `xinput*` import or string. Imports also include `dinput8`
  (DirectInput8Create) and `hid`.
- [S] 2026-12-12: the game looks up `RoGetActivationFactory` through
  GetProcAddress and activates `Windows.Gaming.Input.RawGameController`
  (7 s), `.Gamepad` (11 s) and `.RacingWheel` (65 s). XInput is loaded in
  the process (by the mod) but the game never looked XInput up. A
  GetCurrentReading hook placed through a Gamepad / RawGameController the
  mod created was never called by the game (headset run 3: pad reached the
  game with the menu open). Hooks are now placed through the factories the
  game activates (its controller lists); in xrsim the game's
  RawGameController list returned a controller and its reading was wrapped
  (vtable in Windows.Gaming.Input.dll). Blocking not yet seen working.
- [S] The IGamepad vtable patch installs ("gamepad block: Windows.Gaming.Input
  Gamepad readings wrapped") within a second of the overlay starting with
  the ViGEm pad connected; the game kept running.

## Input, 2026-12-12 (pad block proven)

- [S] The game learns of pads through the Gamepad statics' Added event and
  does not always ask for `get_Gamepads`. The mod now calls the game's own
  statics (`get_Gamepads`, `get_RawGameControllers`, `get_RacingWheels`)
  about once a second; its list detours wrap what they return. Log then
  shows "Gamepad readings wrapped" and "the game reads Gamepad" (9.8 s).
  With `pad_block_test = 1` (readings always blank) full throttle for 5 s
  left the car at 0 km/h with the race timer running (xrsim).
- [S] The game never calls IRawGameController::GetCurrentReading for the
  virtual X360 pad; it reads IGamepad::GetCurrentReading (slot 8).
- [S] XInput in the game process sees the virtual pad. Dear ImGui's Win32
  backend reads XInput slot 0 only and re-checks it only on
  WM_DEVICECHANGE; the overlay now feeds ImGui from all four slots.

## F10 and the window-menu loop (2026-12-12)

- [S] With the overlay opened by F10, Present stopped 1.5 s later. A
  watchdog in the mod (stack of the presenting thread and of the window
  thread when Present stops for 4 s) showed the window thread inside
  DefWindowProc -> uxtheme -> a nested message loop, called from the
  game's window procedure via the mod's. F10 is a system key
  (WM_SYSKEYDOWN/UP); its default handling enters the menu loop. The mod
  now returns 0 for system-key messages of its own hotkeys; afterwards
  the menu ran at 30 frames per second with D-pad and RB working.

## Pause (2026-12-12)

- [S] The game keeps rendering the cockpit camera behind the pause menu
  (full scene passes in a HUD survey of a paused frame), so the cockpit
  test alone keeps the pause menu immersive.
- [S] A float hunt (1.0 in race, 0.0 paused, 8 toggles) left 172
  candidates, none in a usable owner object.
- [S] Dumping the main view (CPresentationCamera), its CPresentation (+0x8)
  and CarPresentation (+0x2F0) in race and pause, three times each: the
  only field equal within each state and different between them is
  CPresentation +0x4A8: 0 in race, a pointer into the exe while paused
  (seen 0x7FF6CF94BD7D after a first value FFFFFFFF00000000). It briefly
  holds other values during a race (12 and 49 ms seen). Used as the pause
  signal when set for 250 ms: four pauses by Esc and four by Start went
  to the virtual screen and back (xrsim layers: one quad at the screen
  distance while paused).
- [S] 2026-12-22, both copies: +0x4A8 is also set while a finished rewind
  waits for "Resume From Here". CCamDriver slots tell them apart: driving 7,
  pause menu 8, rewind waiting 7 and 8. Both copies now use the slots.
- [S] Rejected: "the view matrix stopped changing" (a car standing on the
  grid holds the same view for up to 2.6 s).

## HUD, 2026-12-13

Measured in xrsim races (2880x2880 render) with the mod's draw probes
(`hud_probe`, Ctrl+F12 with `dev_keys`) and eye dumps.

- The game records with **enhanced barriers** (ID3D12GraphicsCommandList7
  ::Barrier, vtable 80); a hook there works.
- A pass binds three targets, the first a full-size RGBA8 target, no depth
  (survey "x3"). Its alpha is inverted: 1 where nothing is drawn
  (`000000/ff` everywhere sampled, race and menus). It goes RENDER_TARGET
  -> SHADER_RESOURCE once a frame. Copying and clearing it did **not**
  remove the race HUD; it held a few small cockpit details. Not the HUD.
- Skipping draws by target class: full-size R11G11B10 scene (all, or only
  6-index quads), the 3-target pass, RGBA16F full-size, RGBA8 full-size,
  half-size and other sizes all leave the HUD. Skipping draws to targets
  whose view the mod never saw created **removes the HUD**. The game copies
  render target views between heaps (CopyDescriptors / Simple); the mod
  now carries view info through those copies.
- The loading picture (track map) is not in the 3-target UI layer either.

## Race HUD, 2026-12-13 (found)

Measured in xrsim races (cockpit, 2880x2880) with the draw survey (F11),
the probes (Ctrl+F12, `tools/automation/probes.sh`) and xrsim dumps.

- The race HUD is drawn as small quads (30-index draws, a few larger)
  into a **full-size RGBA16F target with depth**, through render target
  views the game **copied** (CopyDescriptors) from a staging heap. The
  same target receives a full-screen 3-vertex draw through a view the game
  created itself (the scene composite); the last draw into the backbuffer
  (3 vertices) converts it.
- Skipping draws to copied views removes the HUD and the car's digital
  dashboard (a 1280x720 RGBA8 target, also copied views). Restricting it to
  copied views of full-size RGBA16F targets removes the HUD only (probe 14).
- Binding a texture of our own (same desc, cleared to 0 at its first bind
  each frame) in place of those copied views (probe 15, then the split)
  leaves the scene whole and puts the HUD in our texture: linear colour,
  premultiplied by the game's blend, alpha written. No smear across frames
  (timer digits checked a minute apart). The game ran on through it.
- Ruled out on the way: render passes, ExecuteIndirect, mesh shaders,
  bundles (none in a race frame), compute writes to the backbuffer (its
  usage is RENDER_TARGET_OUTPUT only, 0x20), copies into the backbuffer
  (none). The backbuffer's last draw is not followed by any HUD draw: the
  HUD reaches the backbuffer inside that draw's source.
- 2026-12-14, xrsim (OFXR AER), per-Present counts of redirected binds:
  one HUD pass is 29 binds / 59 draws, recorded in a single command list.
  Between two Presents the game records 2 passes (58 binds) about a third
  of the time, 1 pass or almost none (2-4 binds) otherwise: HUD recording
  is not aligned with Present. A per-Present clear therefore sometimes let
  two passes accumulate; translucent backings then show +4/255 colour with
  the same alpha (about 1 frame in 170). Cleared per list recording
  instead: 0 in 450.
- Unexplained: probe 1 (skip all draws to full-size RGBA16F targets) left
  the HUD in place, also with per-list probe state. Probes 13-15 key on the
  copied view instead and are consistent.

## Loading screen, 2026-12-13

The next race's main view (vertical FOV 72, the cockpit) is created and
rendered while the loading screen shows: in xrsim live from 1.5 s after
creation for ~4 s; run 7 (user) a 0.6 s and a 0.3 s blip. The cockpit
test passes during it. Fixed by requiring a view to be 6 s old.

2026-12-22: not enough. At 4864x4016 (user's Steam log) the cockpit was
rendered behind the loading screen for 10.9 and 9.7 s, so VR came on after 6 s.
Measured in xrsim, both copies, 4 loads:

- [S] CCamDriver slot 5 runs once when the game switches to the cockpit
  camera, slot 6 once when it switches away. Loading ends with one slot-6
  call, before the track fly-by and the pre-race menu; slot 5 runs again when
  the race starts.
- [S] The camera moves under 0.1 m while loading.
- [S] "Restart Race" shows a loading screen too, with the cockpit
  rendered for about 1 s behind it; slots 6 and 5 run at its start.
- [S] Pausing and rewinding call neither slot.

## OFXR AER, 2026-12-14 (xrsim)

OFXR-Bridge build 1185 loads from `CodiesVR_OFXR` as an explicit layer in
front of xrsim. In menus the provider reports bypass. In a Free Play race
at 4608x3696, alternate-eye: game source 60 fps, fresh pairs 30 fps,
provider ready=1, errors 0, frames ended 30/s with a projection layer and
the HUD quad. Pause switches to the virtual-screen quad and back without
resets. [S] log + xrsim dumps; how generated frames look is [H].

## AFW camera, 2026-12-14 (xrsim)

The slot-40 view is rigid (axes unit length); the inverted camera position
in a Free Play race was (517.5, 324.1, 20.8) game units. DLSS in a race:
near 0.1, far 65504, depth inverted (the main view's reverse-depth
projection at +0xA0 says the same; see "AFW depth region"). With the camera recorded, AFW loads,
runs mode 3 at 4608x3696 with motion scale (-4608, -3696) and reports
active. [S] log + xrsim eye dump; picture quality [H].

## AFW depth region and near plane (2026-12-14, xrsim)

- Forza's DLSS tags (slSetTag, SL 2.2.1; set once, not per frame) carry
  no extents, and every input is output-size: colour, depth (format 41),
  motion vectors (format 34) all 2880x2880 at a 2880 output. The picture
  fills only the top-left render-size part: with DLSS Quality, AFW warped
  correctly only when told 2/3 of each side (1.0, 0.58, 0.5 broke the
  image at that fraction). [S] xrsim eye dumps at each fraction
- The game sets the mode with slDLSSSetOptions (mode 3, output 2880x2880)
  and asks slDLSSGetOptimalSettings (mode 3 at 2880x2880 -> 1920x1920;
  also at 5120x2880 -> 3413x1920). Both come through
  slGetFeatureFunction. [S] log
- The main view's reverse-depth projection (+0xA0) has depth terms m22
  -1.53e-6, m23 1, m32 0.1, m33 0: near 0.1, far 65504, the same as DLSS's
  constants. The block at +0x60 is the forward-Z one (m32 -0.1). The
  earlier "near 0.3" reading was wrong; `afw_near` should stay 0. [S] log
- The rendered view can be pitched: submitting the pitched pose with the
  pitched field of view keeps the picture fixed in the world. [S] xrsim
  layer poses (quaternion x -0.048 for -5.5 degrees)

## OFXR AER once-a-second hitch (headset run, 2026-12-14)

- [H] With `frame_generation = ofxr_aer`: a hitch and HUD flicker about
  once a second; gone with frame generation off.
- [S] OFXR's flight log of that race: 55 `continuity_reset` events, each
  followed by `synthesis_initialize` (17-58 ms) and re-priming. Every
  reset comes right after the app's layer count went from 2 (projection +
  HUD quad) to 1 and back: Forza skips its HUD draws on some frames, so
  the HUD panel quad was left out of that pair's submission.
- Fix: the HUD panel resubmits its last released image for up to 250 ms
  when a frame has no HUD (DECISIONS 32). [H] pending.

## OFXR AER with DLSS motion vectors (2026-12-14, xrsim)

- [S] OFXR-Bridge reads only DLSS (NGX) guides: its DLL says FSR/XeSS
  upscaler ingress is unavailable. It finds Forza's DLSS behind
  Streamline (ofxr-ngx-capture log: feature, ~120 evaluations a second)
  but only when DLSS is on in the game's video settings.
- [S] Writing `motion_vectors=dlss` to the ini files is not enough: the
  V1 control block's `motionVectors` field is written back to the layer
  ini, so a control request with 0 turns them off again. With the field
  set to 1, OFXR captures motion (format 34) and depth (format 41) at
  2880x2880 with a 1920x1920 rect and logs per-eye `luke_guide_contract`
  records; pairs 60 fps, ready, 0 errors.
- [S] Picture: in four xrsim eye dumps the generated eye was smeared
  and doubled (hands, wheel, dashboard) while standing still; the real
  eye was clean. Not usable. Cause not investigated (DECISIONS 38).
- OFXR's AER multipliers are 2X and 4X ("AER skips 3X"); its 4X needs
  DLSS multi-frame generation hardware. From the DLL's strings, not run.

## Controller input and window focus (2026-12-14)

- [H] User: mid-race the Xbox pad stopped driving the game (pad still
  connected). The log had a burst of 14 GetClientRect calls at that time
  and nothing else; the VR menu was closed, no test tools ran.
- Windows.Gaming.Input delivers controller readings only to the
  foreground window; with `run_unfocused = 1` the game keeps rendering in
  the headset, so a lost foreground looks like dead controls.
- [S] The log now records each WM_ACTIVATEAPP: "focus: ... lost the
  foreground to <program>.exe" and "in front again" (bounded to 200).
  Verified by opening Notepad over the game and switching back.

## Xbox app / Game Pass copy (2026-12-14)

- [S] Installed at `D:\XboxGames\Forza Motorsport\Content`; executable
  `forza_gaming.desktop.x64_release_final.exe`, package
  `Microsoft.ForzaMotorsport_8wekyb3d8bbwe` 1.859.7102.0 (app id
  `ReleaseFinal`), the same version as Steam's
  `forza_steamworks_release_final.exe`. Same DLLs (Streamline, DLSS,
  FSR2, D3D12Core).
- [S] Started directly from the exe (with XR_RUNTIME_JSON for xrsim) it
  runs; `dxgi.dll` in `Content` is loaded. The process reports its folder
  as `C:\Program Files\WindowsApps\Microsoft.ForzaMotorsport_1.859.7102.0_x64__8wekyb3d8bbwe\`,
  a view of `Content`: files the mod reads and writes there (ini, log)
  land in `Content`.
- [S] With the exe name accepted, the same hooks install: camera probe
  (CPresentationCamera vtable +0x447F2E8, as Steam), the camera seam,
  CCamDriver FOV, Streamline, HUD split; title screen reached, no errors.
  In-race VR not tested: a Horizon Client window took the foreground
  repeatedly, so neither keyboard nor virtual-pad input reached the game.
- [S] Its settings file is `%LOCALAPPDATA%\Packages\Microsoft.ForzaMotorsport_8wekyb3d8bbwe\LocalCache\Local\User_GamingLocalStorageDirectory\ConnectedStorage\ForzaUserConfigSelections\UserConfigSelections`
  (the package folders are links to `D:\WpSystem\<SID>\...` here, as the
  game is on D:). Same format and the same setting ids as Steam's file;
  the user's run had `IDS_Resolution_Label` 1920x1080, fullscreen off.
  The mod patches it as it does Steam's.
- [S] Each `drive:\.GamingRoot` names the Xbox app's install folder:
  "RGBX", a 4-byte version, then the folder as NUL-terminated UTF-16
  (`XboxGames` here).
- [H]/[S] Game Pass headset run (2026-12-14): stayed on the virtual
  screen in the race, flicking into VR every ~2 s; pause menu large and
  head-locked; VR menu showed DLSS 1280x720 -> 1920x1080. Log: the game
  resized its swapchain to 1920x1080 (its own windowed resolution; the mod
  substitutes the render size 3952x2904 for the swapchain, but the game's
  targets follow its setting), main view aspect 1.778, so the cockpit FOV
  capped at 72 degrees and the cockpit test failed. The Steam copy avoids
  this because the mod writes its resolution into UserConfigSelections.
  Fix: the mod now patches the Game Pass copy's settings file too (above);
  the VR menu also says when DLSS's output differs from the swapchain.
- [S] Second headset run: VR while paused, flat screen while driving.
  Cause: the pause signal (CPresentation +0x4A8, Pause section) does not
  hold in the Game Pass copy: one race had it set while driving and zero
  in the pause menu (inverted), another race had it zero throughout. Raw
  dumps of the main view, CPresentation and CarPresentation in race and
  pause (8 dumps, two races) showed no field that is stable across races.
- [S] The cockpit camera's own calls do (per-slot call counters in the
  CCamDriver stubs, 4.3 s windows, Game Pass race): slots 7, 9, 10, 67,
  77, 89 run once a frame while driving and never in the pause menu;
  slot 8 runs once a frame in the pause menu and never while driving.
  The Game Pass copy uses "slot 8 and no slot 7 for 250 ms" as paused:
  four pauses by Esc each went to the virtual screen and back (log), and
  two more in an xrsim race, where the cockpit rendered 108 x 90.7
  degrees head tracked as on Steam. The "renders at most 72" line in the
  user's log was logged one frame after the FOV write, before the game
  applied it; it is now logged only 10 frames after a write.
- [S] Started from the Xbox app's package, the game drops XR_RUNTIME_JSON;
  tests put the manifest path in `forzavr_xr_runtime.txt` beside the DLL.

## Frame limiter (2026-12-22)

Read from the live Game Pass exe (own launch, no debugger) and tested in
xrsim, menus, desktop at 60 Hz.

- [S] Class `Frame11` (member +0x68 of the application object `CForza`),
  vtable slot 83 is the limiter. It picks a mode, stores it at +0x1834,
  and waits (Sleep(1), then a spin) until the mode's time has passed since
  the start in a timer object at +0x16A8, then restarts the timer. It runs
  on the frame thread, so it shows as "game" time, not as Present time.
- [S] Modes: 0 unlocked, 1 the monitor's rate, 30/31, 60/61, 144
  multiplayer. **Unlocked is a limit too**: 1.1 x the recent frame rate, at
  least 60. In multiplayer (two flags behind a static pointer) an unlocked
  game is limited to 60, or to a part of the monitor's rate.
- [S] A 60 fps limit gives what the Game Pass user reported: full rate in
  the intro, about 60 once the menu has loaded, Present and the copy short
  (120 -> 60 fps on the simulated 120 Hz headset). Which mode that user's
  game is in is not known yet; the log now says.
- [S] Separate cause of the same number: with vsync off but without
  DXGI_PRESENT_ALLOW_TEARING, a 60 Hz desktop holds the GPU queue to 60
  (GPU done 16.3 ms after Present, 0.0 with the flag). The Present call
  itself stays at 0.2 ms, so a short Present does not clear the monitor.
  The game sets the flag when unlocked and not with a frame-rate target.
- [S] Changing slot 83 in Frame11's vtable makes the game exit after about
  30 s, three runs of three, also with a detour that only passes on. The
  timer's clock pointer (timer +0x58, in the object) can be replaced.
- [S] Moving the timer's start back from Present comes too late in the
  frame: 68 fps. With the clock jumping ahead on every look at the time:
  120 fps in the menus, limit set to 60 (but see the next point).
- [S] The limiter must stay on while nothing is presented. Skipped on every
  look at the time, the frame thread made 9 passes per shown frame (1 to 1.5
  normally) and the game hung while a track loaded. One skip per Present
  (0.1.2 as released): loads normally.
- [S] **One skip per Present does not lift a real 60 fps limit**: 68 fps in
  the menus, 66 in a race (0.1.2 as released, Game Pass, 120 Hz xrsim, log:
  mode 61, skipped). 60 without a headset session. With the game unlocked
  the limit does not bind here and both copies run at 120, pause and resume
  included.
- [S] Several skips per Present are no answer either: 120 fps, but 5% (4
  skips) to 8% (8 skips) of the frames late. Running the clock faster: 80 fps,
  because the limiter turns its first look at the time into a fixed sleep.
- [S] **0.1.3: our own 5 ms wait in place of the limiter's** (the clock
  function waits, then moves the start back). About 1.5 passes per shown
  frame. Limit really set to 60 (mode 61), Game Pass, 120 Hz xrsim: 120 fps in
  menus, track load, race, pause and resume, 0 to 3 late frames per 600 once
  loaded.
- [S] To test with a limit, set it in the game's settings file **and** run
  with `render_size = 0`: otherwise the mod puts the file back to Unlocked
  at launch. An earlier "race at 60" ran unlocked for that reason; check for
  mode 61 in the log.
- [S] Reflex: the game sets mode 0 and no limit; not involved here.
