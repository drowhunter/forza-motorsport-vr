# Status: ForzaMotorsportVR

_Last updated: 2026-12-10 (repo created from GridLegendsVR; camera probe written, not run)_

## Where things stand

| Piece | State | Proven by |
|---|---|---|
| Build (dxgi.dll proxy, 20 exports at System32 ordinals) | Builds clean, no dxgi/d3d12 import | [S] build + pefile |
| Unit tests (gesture, mono view, window size, recenter, RTTI, AFW x2) | All pass | [S] |
| Proxy loads in the game, writes `forzavr.log` | Not run yet | - |
| Present / Present1 / direct-queue hooks | Written, not run | - |
| Streamline (DLSS) guide capture for AFW | Written, struct layouts from memory, not run | - |
| Camera: RTTI census of camera classes | Ran offline on the exe (`tools/rtti_census`) | [S] |
| Camera: seam | **None proven.** Probe on CPresentationCamera slots 40/42/43/44 written (`camera_probe`), not run | - |
| Picture in the headset | Not run (virtual screen until a camera seam exists) | [H] |
| Overlay (copied from GridLegendsVR) | Builds; OptiScaler parts removed | - |
| HUD split | Not started (Legends shader hashes do not apply) | - |
| Game config (settings file) | Location unknown | - |
| Installer | Copied GridVR bat, not adapted | - |

## What is deployed

Nothing. The game folder still has the user's ReShade (`dxgi.dll_`, disabled)
and Geo3D files. No file of ours has been copied there.

## Open issues

- The game folder looks copied from another machine; no
  `%LOCALAPPDATA%\Forza Motorsport` folder exists. Settings file unknown.
- Streamline `sl::Constants` / `sl::ResourceTag` offsets are unverified: the
  first calls are dumped raw to the log so they can be checked.
- Console title in `log.cpp` still says GridVR; dead OptiScaler quad code in
  `xr_head_tracker.cpp`.

## Next

1. [S] `vrmod.py check`, then launch the game with the proxy (stage
   `dxgi.dll` into the game folder), confirm `forzavr.log` shows the direct
   queue and Present. Needs the game not to be running under the user.
2. [S] With `camera_probe = 1`: read which camera objects call which slots
   and the matrices they carry, in cockpit view in a Free Play race.
3. [S] With `camera_probe = 44` (then 40), developer keys on: hold F7 and
   compare screenshots. A change proves the seam.
