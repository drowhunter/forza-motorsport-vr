# Status: ForzaMotorsportVR

_Last updated: 2026-12-10 (camera seam found and proven on the monitor and in xrsim)_

## Where things stand

| Piece | State | Proven by |
|---|---|---|
| Build, 7 unit tests | Pass | [S] |
| Proxy loads, `forzavr.log`, Present + DIRECT queue | Working | [S] log |
| Game stays up with the mod | Yes, with `input_hook = 0` (default) | [S] |
| OpenXR session | Starts on xrsim; session runs | [S] |
| Camera seam (CPresentationCamera slot 40) | **Working**: head pose moves the 3D view, all directions right | [S] screenshots + xrsim |
| Stereo eyes | Two eyes at +-3.5 cm in xrsim dumps, alternate-eye | [S] xrsim dump; depth [H] |
| Picture in a real headset | Not tried | [H] |
| Immersive vs virtual screen | Immersive whenever a main 3D view exists, **menus included** (garage camera) | [S] |
| Immersive drop-outs | Seen several times for ~9.5 s each; diagnostic logging added, cause unknown | [S] |
| FOV to match the headset | Not done: game renders its own 16:9 FOV, cropped into the eye | [S] |
| Input blocking while menu open | Off (XInput patch kills the game) | [S] |
| Streamline (DLSS) guides for AFW | Wrapped (slSetTag / slSetConstants / slEvaluateFeature found); layouts not yet checked | - |
| AFW camera base matrix | Not wired for Forza | - |
| HUD split, game config, installer | Not started | - |

## What is deployed

`Z:\SteamLibrary\steamapps\common\Forza Motorsport\dxgi.dll` = current
build (camera seam on, probe off). No `forzavr.ini` (defaults). The user's
ReShade `dxgi.dll_` is untouched. `forzavr_origin.ini` and `xrsim.log` were
written by test runs. The game's own settings now use the **Cockpit** camera
(Gameplay & HUD > Camera View), changed during the hunt.

## Open issues

- Menus go immersive (the garage camera passes the main-view test).
- Immersive drop-outs of ~9.5 s (see the new log line "last main view ...").
- FOV: writing `+0x178` has no effect; find where the projection is built,
  or use the game's own Custom Camera FOV.
- AFW: `xr12::SetRenderCameraBase` expects Legends' convention; not called.

## Next

1. [H] First headset test (HEADSET-TESTS round 1).
2. [S] Race / menu flag for immersive switching; drop-out cause.
3. [S] FOV seam.
