# Decisions

Numbered, never deleted. Rejected ideas stay, marked Rejected.

1. **Standalone repository** (`D:\Modding\ForzaMotorSportVR`), sources copied
   from GridLegendsVR and renamespaced `gridvr` -> `fmvr`. The user's choice.
2. **`dxgi.dll` proxy**, not `d3d12.dll`: the exe imports d3d12 by ordinal
   with the Agility SDK, and a dxgi proxy is known to load here. The real
   DLL is loaded from System32 by absolute path; exports and ordinals match
   System32; undocumented exports are assembly tail jumps.
3. **No OptiScaler.** The game ships DLSS; AFW's depth and motion vectors
   are taken from the game's own Streamline calls (`slSetTag`,
   `slSetConstants`, `slEvaluateFeature`) by wrapping what `GetProcAddress`
   returns for `sl.interposer.dll`. FSR2 path deferred.
4. **No debugger.** All probing from inside the DLL (earlier attempt lost the
   game to Cheat Engine and RenderDoc).
5. **Camera seam probe by vtable slot, not inline patch.** CPresentationCamera
   is located through RTTI at run time, so no RVA is hard-coded; the probe is
   off by default (`camera_probe = 0`) and never writes the game's matrix,
   only passes a modified copy.
6. **Virtual screen until a seam is proven.** Without a camera hook the mod
   shows the game on a flat panel in the headset, with the overlay working.
7. **The camera seam is CPresentationCamera slot 40** (world-to-view
   matrix), hooked in every table that holds the same function, located by
   RTTI. The pose is composed as V' = V * H^-1 with H the eye pose mirrored
   in Z into the game's left-handed frame. Slot 44 rejected: no visible
   effect.
8. **No inline code patches.** The XInput patch ended the game within
   seconds; `input_hook` defaults to off. Input blocking while the menu is
   open needs another way (rejected for now: patching XInput).
9. **Main view by the camera's own aspect / FOV fields**, not by object
   identity: objects are reused between menu and race.
10. **Eye view clipped to what the game rendered.** The head tracker takes
    the frame's real tangents from the projection (`SetRenderedTangents`)
    and never claims a wider FOV than was rendered: black borders instead of
    a stretched picture.
11. **FOV widened through CCamDriver +0x230**, found by an in-process value
    hunt, object captured by vtable stubs that record `this` (allocated
    code, no game code changed). The game's +7 degree offset is learned once
    while unwidened; the game's own value is restored when leaving the
    cockpit. Rejected: writing the CPresentationCamera FOV / projection
    (outputs), the game's slider (max 65).
12. **Immersive only while CCamDriver is rendered** (`camera_cockpit_only`),
    so the garage and menus stay on the virtual screen.
13. **Render size through a resized game window.** Forza in windowed mode
    renders at its window's client size ("Native window resolution"; the
    resolution in `UserConfigSelections` is ignored). The mod sets the game
    to windowed in that file (backup `*.fmvr-backup`, motion blur off too)
    and resizes the window to `render_size` high and as wide as the
    headset's horizontal FOV needs at the game's ~90.7 degree vertical cap,
    larger than the monitor (WM_GETMINMAXINFO answered). Default 2880.
    Rejected: GRID Legends' window shrink (Forza would shrink its render),
    a 16:9 render (the eye used ~60% of it).
    Amended 2026-12-11: the game resizes its window back to the monitor on
    its own schedule (repeatedly on a single 5120x1440 monitor), so the
    mod puts its size back after each game WM_SIZE (posted, at most 30
    times). Rejected: bending the game's resize in WM_WINDOWPOSCHANGING to
    the render size: with no size change the game never resized its
    swapchain (stayed 2560x1440, xrsim run 2026-12-11 16:15).
14. **Controller blocking through Windows.Gaming.Input.** The game reads
    the pad through `Windows.Gaming.Input.Gamepad` (UTF-16 class names in
    the exe; no XInput import or string). The mod swaps
    `IGamepad::GetCurrentReading` (slot 8) in the shared vtable in
    Windows.Gaming.Input.dll once a pad is connected, and zeroes the
    reading while its menu is open. The mod's own reads use XInput and are
    unaffected. Wheels (`RacingWheel`, `RawGameController`) are not blocked.
15. **Menu screen (OSD) distance default 1.4 m** (was 2.2), at the user's
    request.
17. **Render size experiments off by default.** `resize_hook` (size
    substituted in ResizeBuffers) and `monitor_spoof` (render size reported
    as the monitor's) are built in but off: neither makes the game render
    the headset's aspect (ENGINE-NOTES, headset run 3). The headset FOV is
    remembered in `forzavr.ini` (`headset_fov_h/v`) so the size is known at
    start-up. The game's own OutputDebugString is silenced
    (`mute_debug_output`).
18. **Controller blocking through the game's own WGI factories**
    (supersedes the object-on-our-thread part of 14): RoGetActivationFactory
    as the game resolves it is wrapped; the statics' controller-list getters
    and each returned controller's GetCurrentReading are vtable-hooked.
    Gamepad readings are zeroed, RawGameController buttons released,
    switches centred and axes held where they were, RacingWheel buttons and
    pedals released (wheel angle kept).
16. **Render resolution chosen as pixels per degree.** The overlay slider
    (10-50) sets pixels per degree at the view's centre along the height
    (vertical FOV capped at the game's 90.7); the height is
    ppd x 2 x tan(V/2) x 57.3, rounded to 8, stored as `render_size`; the
    effective resolution (width from the headset FOV) is shown above it.
    Applied 1 s after the last change so d-pad steps give one restart
    prompt. Replaces the fixed-size list.
19. **Virtual window** (`virtual_window = 1`, `monitor_spoof = 1`,
    `monitor_spoof_mask = 20`; supersedes the window resizing of 13 and the
    experiments of 17). Forza picks its window size at start-up from the
    current display mode (`EnumDisplaySettingsW(ENUM_CURRENT_SETTINGS)`)
    and the DXGI mode list, and renders at that size. The mod reports the
    render size for both (the largest DXGI mode is replaced; reporting only
    the current mode hangs the game, which does not find it in the list),
    answers the game's `GetClientRect` / `GetWindowRect` and WM_SIZE with
    it, creates the swapchain at it with `DXGI_SCALING_STRETCH`, and keeps
    the real window `window_size` wide on screen. Import-table and vtable
    redirects only. The size is fixed for the session; a new size applies
    at the next start. `GetSystemMetrics`, `GetMonitorInfo`,
    `EnumDisplayMonitors` and the DXGI output description had no effect
    on the size and are left real (mask bits 1, 2, 32, 8).

20. **Pause menu by a presentation field** (`pause_screen = 1`): the main
    view's CPresentation +0x4A8 is set only while paused; set for 250 ms
    means the game is shown on the virtual screen. Rejected: a frozen view
    matrix (also true on the grid). Accepted risk: an offset, not a
    signature; a game update can break it, then the pause menu is simply
    immersive again.

21. **The overlay reads all XInput slots itself** (ImGui's gamepad code
    compiled out with `IMGUI_IMPL_WIN32_DISABLE_GAMEPAD`), and the mod's
    hotkeys never reach DefWindowProc as system keys (F10 menu loop).

22. **Render resolution as a dropdown** (user's choice; replaces the
    slider of 16, same formula and `render_size`). Entries: "Leave it to
    the game", then 10-50 pixels per degree in steps of 5, each with its
    resolution (render heights when the headset's FOV is unknown). A saved
    size that matches no entry is listed as "custom". Picking an entry
    applies, saves and asks for a restart at once.

23. **Limited logs count with a saturating counter** (`log::CountCall`,
    stops at 2^20) and the log stops at 100 MB. A plain `fetch_add` on an
    int wrapped after 2^31 hook calls (~25 min) and logged every call.

24. **A new main view counts as the race only once it is 6 s old**, plus
    1.5 s of being live. Rejected: the game's UI layer covering the screen
    (the loading picture is not in it) and a settle time alone (the blip
    lasted up to 4 s). Cost: up to 6 s of virtual screen at the start of a
    race whose view is created at the start.

25. **Hotkeys may carry Ctrl / Alt / Shift** (low byte the key, + 0x100
    Ctrl, 0x200 Alt, 0x400 Shift; old values stay valid). A hotkey with
    modifiers needs exactly those held and the game's window in front, so
    Ctrl/Alt + arrows do not move the seat while typing elsewhere. Seat
    defaults: Ctrl+Up/Down, Ctrl+Right/Left, Alt+Up/Down (user's choice for
    up, right, forward; the opposites added). Menu screen distance default
    1.9 m (user's choice).

26. **No log in release builds unless asked for** (`log = 1` in
    forzavr.ini, or the Debug tab's "Write forzavr.log", from the next
    start). Debug builds log by default. With the log off nothing is
    formatted. Test launches (`trial.sh`) write `log = 1`.

27. **Race HUD split by redirecting the game's own HUD draws** (not by
    copying a finished UI layer). While the headset is in an immersive
    race and the HUD mode is panel or hidden, binds of copied render target
    views of full-size RGBA16F targets are replaced by a view of the mod's
    own texture, cleared at its first bind each frame. The eye images then
    have no HUD and the panel shows the HUD with the game's own alpha
    (shader mode `kLinearAlpha`: linear to sRGB, premultiplied). Only
    OMSetRenderTargets arguments change (vtable hook); no game code is
    patched. The panel swapchain is RGBA8 whatever the HUD texture's
    format. Menus and pause keep the earlier path. Rejected: the 3-target
    RGBA8 UI layer (not the HUD, decision kept off by `kUiLayerSplit`).

28. **Frame generation is one setting: off, AFW or OFXR AER**
    (`frame_generation`; old `afw_enabled` / `ofxr_enabled` lines still
    load). OFXR AER uses tig3rmast3r's OFXR-Bridge 0.4.x (GPL-3.0) as a
    private explicit OpenXR layer from `CodiesVR_OFXR` beside the mod,
    loaded only in this process (XR_API_LAYER_PATH and
    OFXR_BRIDGE_PROFILE_DIR set around xrCreateInstance; the tray's
    implicit layer is suppressed). The head tracker submits only complete
    fresh left/right pairs with each eye's own pose and FOV; menus bypass
    generation; AFW is off in this mode. The layer is picked at instance
    creation, so switching needs a restart. The bridge's binaries are not
    committed (only `THIRD_PARTY/OFXR-Bridge/README.txt`).

29. **AFW's camera comes from the live seam, not DLSS's camera constants.**
    At each tracked eye the slot-40 view matrix V (world-to-view,
    row-vector, left-handed) is inverted into GridLegendsVR's camera base
    (rows right, up, backward = -forward, position), so the base and the
    head pose applied to the same frame match exactly. Clip planes come
    from Streamline's slSetConstants (near / far of the depth DLSS
    receives). Rejected: Streamline's cameraPos/Right/Up/Fwd for the base
    (set after the seam, possibly already head-posed).

30. **One PureDark plugin in the package; OFXR ships beside it** (user's
    choice). The `dist` package and setup carry PDAFWPlugin.dll only in
    `THIRD_PARTY\PureDarkAFW` (where the mod looks first; PureDark's .bat
    helpers left out). OFXR-Bridge ships as its layer DLL, its GPL-3.0
    notices and our `ofxr_explicit.json`, installed to `<game>\CodiesVR_OFXR`;
    the release's own PDAFWPlugin.dll, Vulkan, DLSS-G/NR and FSR 3.1 files
    are left out (dist fails if a PDAFWPlugin lands in the OFXR folder). A
    `CodiesVR_OFXR` or plugin the user placed is kept; uninstall removes only
    what setup placed (marker files). An existing non-mod dxgi.dll (ReShade)
    is kept as `dxgi.dll.fmvr-original` and put back on uninstall; ReShade
    does not run while the mod is installed (the proxy loads System32's
    DXGI).

31. **The OFXR folder is `<game>\OFXR`** (user's choice, 2026-12-14),
    not `CodiesVR_OFXR` as in 28 and 30: this mod is not a CodiesVR mod.
    The loader, setup, package and README use `OFXR`; nothing else
    changes.

32. **The HUD panel holds its last image for up to 250 ms** when a frame
    brings no HUD (Forza skips its HUD draws on some frames). The quad is
    resubmitted without acquiring a new image, so the layer set stays the
    same: OFXR AER resets its frame history whenever the layer count
    changes (ENGINE-NOTES "OFXR AER once-a-second hitch"), and without
    OFXR the panel no longer blinks. Rejected: rendering the HUD on the
    half-pair Present (an extra acquire outside the pair's frame).

33. **AFW's depth near plane can be overridden live** (`afw_near`, VR
    menu slider; 0 = the near plane the game gives DLSS). Headset run
    2026-12-14 showed a transparent ghost of the steering wheel with AFW.
    DLSS is told near 0.1 in a race, but the cockpit view's own projection
    block says 0.3 (ENGINE-NOTES "AFW camera"); a near plane 3x too small
    makes near objects read 3x closer and over-shifts them in the
    cross-eye warp. Which is right is [H]; the slider lets the user line it
    up in the headset before a fixed value is chosen.

34. **AFW's render size comes from DLSS's options** when the DLSS tags have
    no extents (Forza's case): the mode from slDLSSSetOptions, the size
    from slDLSSGetOptimalSettings for that mode and output (else the mode's
    standard ratio), wrapped through slGetFeatureFunction. Only untagged,
    output-size inputs are narrowed. Rejected: asking the user for the DLSS
    mode; reading the depth buffer to find its filled region.

35. **Race frames without a HUD still get AFW**: the warp reads a copy of
    the backbuffer (the scene alone) instead of skipping the frame.

36. **The rendered view is pitched to the middle of the headset's vertical
    field of view** (`centre_view`, on by default, live). The game's
    frustum is symmetric and capped at 90.7 degrees high; on headsets that
    see further down than up the shortfall otherwise all lands at the
    bottom. The submitted pose carries the pitch, so the picture stays
    fixed in the world. Supersedes nothing; 33 stays as a manual override
    but its premise (near 0.3) was wrong: the depth's near plane is 0.1.

37. **The redirected race HUD texture is cleared at the first redirected
    bind of each command list recording** (a hooked Reset starts a new
    one), in the game's own list. Forza records the HUD pass out of step
    with Present, so the earlier once-per-Present clear sometimes let two
    passes land on one texture (the dial "dimming"). Rejected on the way
    (2026-12-14): clearing from the reader after the panel took the
    texture: the bright frames stayed (its clear is not ordered with the
    game's next HUD pass), and it could wipe a pass that ran first.
    The full-screen-UI test (two UI binds of the backbuffer) is counted
    per command list as well.

38. **OFXR AER stays on optical flow; the game's DLSS motion vectors are
    not offered** (2026-12-14). Rejected after an xrsim test: with DLSS
    Quality on and OFXR's motion-vector switch set, OFXR captured Forza's
    DLSS depth and vectors and paired them with each eye, but every
    generated eye was smeared and doubled, with the car standing still
    (ENGINE-NOTES "OFXR AER with DLSS motion vectors"). The code is kept
    on the local branch `experiment/ofxr-dlss-vectors`.

39. **Steam and Xbox app / Game Pass copies are both supported**
    (2026-12-14). The mod recognises either executable
    (`vr12::Edition`); restart goes through `steam://rungameid` or the
    package's `shell:AppsFolder\...!ReleaseFinal`. Each copy's own
    `UserConfigSelections` is patched the same way (Game Pass:
    `%LOCALAPPDATA%\Packages\Microsoft.ForzaMotorsport_8wekyb3d8bbwe\LocalCache\Local\User_GamingLocalStorageDirectory\...`;
    first left alone, which kept the game at 1920x1080 and broke the race). The setup lists every copy it finds
    (Steam libraries; `<drive>:\<.GamingRoot folder>\Forza Motorsport\Content`)
    with a checkbox each, plus "another folder" and cancel
    (`installer/setup/choose-game-folders.ps1`, packaged under `setup\`).

40. **The mod also forces ray tracing off and the frame rate unlocked**
    (2026-12-14, user's requirement for good quality): `IDS_RaytracingQuality_Label`
    = IDS_Off, `IDS_Framerate_Label` = IDS_FramerateUnlocked (value names
    as the game wrote them in both copies' files), with windowed ("Native
    window resolution") and both motion blur options off as before.
    RTAO / RTGI quality are left to the user.

41. **Pause on Game Pass from the cockpit camera's update calls**
    (2026-12-14). The Steam copy's pause field (CPresentation +0x4A8) holds
    unrelated values in the Game Pass copy. The Game Pass copy now counts
    calls to CCamDriver slots 7 (driving) and 8 (pause menu) in the stubs
    that already record the camera object (no game code changed). Steam
    keeps the field, which was verified there; switching Steam too would
    need its own test.

42. **VR menu key F4 instead of F10** (2026-12-15, user): F10 opens
    OFXR-Bridge's own menu. Settings with menu_shortcut_version < 2 and
    the menu key on F10 move to F4 (version 2 is saved). Alt+F4 is not
    the menu: with Alt held F4 does not open it, and the window procedure
    lets Alt+F4's system key messages through so Windows closes the game.

43. **Present with tearing allowed while the headset runs** (2026-12-22,
    `present_tearing = 1`, default). The headset paces the game; without
    the flag a 60 Hz desktop still could (ENGINE-NOTES, Frame limiter).
    Costs possible tearing in the desktop window only.

44. **Skip the game's frame limiter while the headset runs** (2026-12-22,
    `uncap_frame_rate = 1`, default). Done through the limiter's own clock
    pointer, in the object: its wait is replaced by one of 5 ms, 200
    passes a second at most (0.1.3). Rejected: no wait at all (a track
    load hung), one skip per Present (0.1.2; 66-68 fps against a real
    60 fps limit), several (late frames), a faster clock (80 fps), a vtable hook (the game exits), and
    moving the start time from Present (too late). The multiplayer limit is
    the game's rule for online races and stays in force.

45. **Loading ends when the game switches the cockpit camera off**
    (2026-12-22, 0.1.4). A new main view goes immersive only after that, or
    after 10 m of driving for a race without a pre-race menu; every
    switch-off starts the 1.5 s wait again (Restart Race). Replaces relying
    on the 6 s age alone, which long loads outlast. Pause comes from the
    cockpit camera's update calls in both copies, so a finished rewind stays
    in VR. Rejected: a longer fixed time (load time depends on resolution
    and PC).
