# Instructions for coding agents

This repository builds ForzaMotorsportVR, an OpenXR VR mod for Forza Motorsport
(2023, Steam app 2440510, DirectX 12). It is a port of GridLegendsVR
(`D:\Modding\GridVR`): the overlay, recentring, AFR / mono renderer and the
PureDark AFW plugin come from there. The camera, HUD split, game config and
upscaler guides (DLSS through NVIDIA Streamline) are Forza-specific.

Before doing any work, read `C:\Users\tj\.claude\skills\vr-mod\SKILL.md` and
follow it. Then start at `docs/STATUS.md`.

- Tools: `python C:\Users\tj\.claude\skills\vr-mod\scripts\vrmod.py <tool> ...`
  from this folder (profile `vrmod.json`). Generated files go under `build/`.
- Run `vrmod.py check` first. If the game is running and you did not start
  it, do not send input or attach: ask the user. To deliver a build while
  they play, stage it for the next launch.
- **No debugger, no Cheat Engine, no RenderDoc on this game.** The earlier
  attempt (`D:\_vrsrc\ForzaMotorsportVR`) saw the game exit under each. Probe
  from inside the mod's DLL only (`inwatch`, the camera probe, the logs).
- Test automation and the menu route: `tools/automation/README.md`.
- Part of the exe's code is encrypted on disk; read live code from inside
  the process when the static bytes make no sense.
- Never install drivers. Only the user can verify what is seen in the headset.
- **No inline code patches** (the XInput patch killed the game in 8 s).
  Vtable and IAT patches are tolerated.
- Offline / Free Play only. Never test online modes.
- Project documents live in `docs/`: `STATUS`, `ROADMAP`, `PLAN`,
  `ENGINE-NOTES` (measured facts with how they were verified), `DECISIONS`
  (numbered, never deleted), `HEADSET-TESTS`. Mark items `[S]` (provable
  without the headset) or `[H]` (only the user can judge). Update them in the
  same commit as the code.
- Feature checklist: `D:\Modding\GridVR\docs\VR-MOD-FEATURE-BASELINE.md`.
- FH6VR material (Forza Horizon) is closed-licence: concepts only, never code
  or offsets.

## Build

    cmake -B build -A x64 -DFETCHCONTENT_SOURCE_DIR_OPENXR=<openxr-src> -DFETCHCONTENT_SOURCE_DIR_IMGUI=<imgui-src>
    cmake --build build --config Release --target ForzaMotorsportVR tests

Output: `build/Release/forza/dxgi.dll` (proxy for System32 dxgi.dll).

## Git

No remote yet. Never push unless asked.
