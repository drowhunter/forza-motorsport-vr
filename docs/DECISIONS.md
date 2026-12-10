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
