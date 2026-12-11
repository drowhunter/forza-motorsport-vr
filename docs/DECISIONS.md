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
13. **Square render size through the game's settings file**, as in GRID
    Legends: the overlay's render resolution writes `UserConfigSelections`
    (windowed, `IDS_Resolution_Label` = NxN, motion blur off) for the next
    start; a backup is kept as `*.fmvr-backup`. Off by default
    (`render_size = 0` leaves the file alone) until the game is seen to accept
    a square windowed size and the motion blur value names.
