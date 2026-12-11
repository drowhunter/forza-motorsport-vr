# Driving Forza Motorsport for tests

Run from the repository root with `VRMOD_PROFILE` set to `vrmod.json` when
importing the skill's `camfind` modules directly.

- `key.py KEY[,KEY...]` - scan-coded key presses to the foreground window.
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
