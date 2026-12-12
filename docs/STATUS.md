# Status: ForzaMotorsportVR

_Last updated: 2026-12-11 (round 2 part 1: no immersion on the ultrawide, pad reached the game; fixes built)_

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
| Input blocking while menu open | Keyboard/mouse in the window procedure; pad through a Windows.Gaming.Input IGamepad vtable patch (the game does not use XInput). Hook installs [S]; blocking not yet exercised | [S] hook; [H] pending |
| Streamline (DLSS) guides for AFW | Wrapped (slSetTag / slSetConstants / slEvaluateFeature found); layouts not yet checked | - |
| AFW camera base matrix | Not wired for Forza | - |
| Render size for the headset | Windowed + window resized to 2880 high, width from the headset FOV; game follows (3920x2880 on xrsim, 108 x 90.7 degrees rendered). On the user's single 5120x1440 monitor the game kept resizing its window back and rendered 5120x1440; the mod now puts the size back after every game resize: in xrsim the game reset to 2560x1440 at 32 s, the mod put it back and the swapchain followed to 3920x2880. Chosen in the overlay with a pixels-per-degree slider (10-50, effective resolution shown above it; applied 1 s after the last change) | [S] xrsim; [H] pending |
| HUD split, installer | Not started | - |

## What is deployed

`Z:\SteamLibrary\steamapps\common\Forza Motorsport\dxgi.dll` = current
build (camera seam on, probe off). The user's `forzavr.ini`, with
`screen_distance` set to 1.4 (the new default). The user's
ReShade `dxgi.dll_` is untouched. `forzavr_origin.ini` and `xrsim.log` were
written by test runs. The game's own settings now use the **Cockpit** camera
(Gameplay & HUD > Camera View), changed during the hunt. Since 2026-12-11
the mod has set the game to windowed with motion blur off
(`UserConfigSelections`; the user's previous file is kept as
`UserConfigSelections.fmvr-backup`).

## Open issues

- **Headset run 3 (2026-12-12):** (1) pad still reached the game with the
  overlay open; (2) the loading screen sometimes very large and head
  locked; (3) the pause menu head locked and huge (should be a virtual
  screen); (4) "45 ppd" with DLAA looked low resolution and soft: the game
  rendered 5120x1440 all session (ENGINE-NOTES). (1) rebuilt through the
  game's own controller factories, untested; (2)-(4) not fixed. Testing is
  blocked by the system-wide debug-output stall.

- Headset run 2 (2026-12-11 16:02): the race stayed on the virtual screen.
  The render was 5120x1440 (aspect 3.56) and the main-view test allowed at
  most 2.9. Now up to 4.0 (the 3 : 1 mirror is excluded by its 15 degree
  FOV); in xrsim the race went immersive again [S].

- Pause menu stays immersive (cockpit renders behind it); needs the HUD/UI
  split.
- Run 1 was at 1920x1080 (about 12 pixels per degree in the eye): aliased.
  Now 2880 high (about 28 pixels per degree); TAA under alternate-eye
  stereo may still blur or alias (headset check).
- The desktop window is larger than the monitor (it is the render).
- A program on this PC holds the debug-output (DBWIN) buffer and stopped
  reading: the game's own debug output then stalls it (133 s to start on
  2026-12-11 13:32). Not the mod; the user needs to close it.
- The game crashes at startup without the mod when Windows shows only a
  1920x1080 "WinDisc" display (ENGINE-NOTES, Game settings).
- FOV beyond 90.7 degrees vertical (taller headsets) is cropped.
- AFW: `xr12::SetRenderCameraBase` expects Legends' convention; not called.

## Next

1. [H] Headset round 2 again: immersion in the race, pad blocked while the
   menu is open, render size on the ultrawide (log lines "render size put
   back", "headset swapchain 2: WxH").
2. [S] HUD / UI split (pause menu, HUD panel).
3. [H] Headset round 2 also covers sharpness at the new render size.
