# Status: ForzaMotorsportVR

_Last updated: 2026-12-11 (headset round 1 answered; FOV matched; menus flat)_

## Where things stand

| Piece | State | Proven by |
|---|---|---|
| Build, 7 unit tests | Pass | [S] |
| Proxy loads, `forzavr.log`, Present + DIRECT queue | Working | [S] log |
| Game stays up with the mod | Yes, with `input_hook = 0` (default) | [S] |
| OpenXR session | Starts on xrsim; session runs | [S] |
| Camera seam (CPresentationCamera slot 40) | **Working**: head pose moves the 3D view, all directions right | [S] screenshots + xrsim |
| Stereo eyes | Two eyes at +-3.5 cm in xrsim dumps, alternate-eye | [S] xrsim dump; depth [H] |
| Picture in a real headset | Round 1: tracking, directions, stereo, recentre OK; picture warped (FOV) | [H] |
| Immersive vs virtual screen | Immersive only while the cockpit camera renders; garage and menus flat. Pause menu still immersive | [S] |
| Immersive drop-outs | Were menu camera changes (garage FOV 53 -> 19); not seen while driving [H] | [S] |
| FOV to match the headset | Done: cockpit widened to the headset (game caps 90.7 vertical); eye view clipped to the rendered frustum | [S] xrsim; [H] pending |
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

- Pause menu stays immersive (cockpit renders behind it); needs the HUD/UI
  split.
- The game renders 16:9 at ~122 x 91 degrees: only ~60% of the width is
  used by the eye. A squarer render size would put the pixels where the
  headset needs them.
- FOV beyond 90.7 degrees vertical (taller headsets) is cropped.
- AFW: `xr12::SetRenderCameraBase` expects Legends' convention; not called.

## Next

1. [H] Headset round 2 (FOV and menus).
2. [S] HUD / UI split (pause menu, HUD panel).
3. [S] Render size / aspect for the headset.
