# Driving Forza Motorsport for tests

Run from the repository root with `VRMOD_PROFILE` set to `vrmod.json` when
importing the skill's `camfind` modules directly.

- `key.py KEY[,KEY...]` - scan-coded key presses to the game window. It
  refocuses the game once and refuses (exit 1) if the game is still not
  in front, so keys never land in another program.
- `FMVR_EDITION=gamepass` before `trial.sh` / `race.sh` runs the Game Pass
  copy (profile `vrmod_gamepass.json`). Its title screen ignores injected
  keys while another window (Horizon Client) holds the foreground.
- `race.sh ["<ini lines>"]` - launch the current build (via `trial.sh`),
  wait for the first Present, drive to a standing start, screenshot. Some
  launches (often right after killing the game) take 10+ minutes before the
  first Present; keys sent earlier ended up in Private Multiplayer once.
  Always look at the final screenshot.
- `probes.sh FIRST LAST` - in a race with `dev_keys = 1`: step the HUD draw
  probe (Ctrl+F12) through FIRST..LAST with a screenshot each
  (`build/camfind/shots/probeN.png`), then back to 0. Probe meanings:
  `src/hooks/dx12_hud_survey.cpp`, g_hudProbe.
  The menus take the keyboard (Enter, Esc, arrows). Once the virtual pad has
  been used in a race, the race listens to the pad only (`vrmod.py pad ...`).
- `event.py` - on the Quick Event screen: Timed Race, long timer, 0 Drivatars.
- `dirtest.py N` - presses Insert N times (camera probe: 1 = slot 40), holds
  F1 / F2 / F3 for a screenshot each, prints the picture difference and writes
  `build/camfind/shots/dir_*.png`. Needs `dev_keys = 1` and `camera_probe = 1`.

## Route to a standing start (cockpit view saved in the game's settings)

    vrmod.py game launch           (xrsim runtime from vrmod.json)
    wait ~40 s for the title screen
    key.py enter                    title -> Home (sometimes the Welcome Center: then esc)
    key.py down,enter               Race
    key.py down,down,down,enter     Free Play
    key.py enter                    Quick Event Setup
    key.py down,enter               2017 Acura NSX
    event.py                        Timed Race, 0 Drivatars
    key.py enter ; key.py enter     Accept All, OK
    wait ~80 s                      pre-race menu
    key.py enter                    Start Race; ~25 s to the grid

Take a screenshot after each step; the cursor position in Home is remembered
between visits. In-race pad: Start pauses, Back toggles pit assist, Y is
rewind (B cancels). Camera view is set in Settings > Gameplay & HUD > Camera.

## Value hunt (no Cheat Engine)

With `dev_keys = 1` the mod reads `fmvr_hunt.cmd` in the game folder
(`src/common/dev_hunt.h`): `scan`, `next`, `list`, `poke`, `set`, `watch`,
`owner`. `hunt.sh "<command>"` runs one and prints the result;
`poketest.py <value> a-b ...` pokes candidate ranges while taking screenshots.
`fovslider.sh left|right N` moves the Cockpit Camera FOV slider from a race
(pause > Settings > Gameplay & HUD) and saves. `route.sh` launches and drives
to a standing start. `trial.sh` (used by route.sh) lives with the scratch
scripts: copy the build, write `forzavr.ini`, launch with `vrmod.py game
launch`.
