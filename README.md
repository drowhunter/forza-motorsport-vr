# ForzaMotorsportVR

An OpenXR VR mod for Forza Motorsport (2023) on PC: head-tracked cockpit
view in stereo, the menus on a virtual screen, and an in-headset settings
menu. Work in progress: see `docs/STATUS.md`.

Built from the GridLegendsVR mod: the same in-headset menu, recentring,
alternate-eye stereo or mono rendering, and optional frame generation
(PureDark AFW fed from the game's own DLSS inputs, or OFXR-Bridge AER).

If you enjoy it, you can support the work on Ko-fi:
[ko-fi.com/drowhunter](https://ko-fi.com/drowhunter)

## Supported game versions

| Store | Game version | Tested |
|---|---|---|
| Steam | 1.859.7102.0 (Steam build 18920732) | Yes: headset and simulated headset |
| Xbox app / PC Game Pass | 1.859.7102.0 | Tested in a headset: races, pause menu, picture |

Other versions may break the mod after a game update. Single player and
Free Play only; do not use the mod online.

## Install

1. Close the game.
2. Unpack the whole zip anywhere and run `ForzaMotorsportVR-Setup.bat`.
3. A window lists every copy of Forza Motorsport the setup found:
   - **Steam**: `...\steamapps\common\Forza Motorsport`
   - **Xbox app / Game Pass**: `<drive>:\XboxGames\Forza Motorsport\Content`
     (or the folder the Xbox app was set to install to)

   Tick the copies to install to (one, the other or both), or press
   **Choose another folder...** to pick a game folder yourself, or
   **Cancel** to change nothing. `ForzaMotorsportVR-Setup.bat /console`
   asks the same in the console window.

For each copy, the setup copies `dxgi.dll` next to the game's executable,
PureDark AFW to `THIRD_PARTY\PureDarkAFW`, OFXR-Bridge to `OFXR` and a
starting `forzavr.ini` (logging off; an existing `forzavr.ini` is kept). An
existing `dxgi.dll` (ReShade or another mod) is kept as
`dxgi.dll.fmvr-original` and put back when you uninstall.

**Game Pass copy:** the mod goes in the game's `Content` folder inside the
Xbox app's install folder (`XboxGames` by default). If Windows refuses the
copy, run the setup as administrator. As with Steam, the mod sets the
game's settings itself when the game starts.

## Game settings the mod sets

Each time the game starts, the mod sets these in the game's settings file
(a backup `UserConfigSelections.fmvr-backup` is kept beside it):

| Setting | Value | Why |
|---|---|---|
| Display mode | Windowed | Resolution then shows "Native window resolution": the game renders at the size the mod gives its window, the headset's render size |
| Motion blur, Motion blur in cockpit | Off | Blur smears between frames that belong to different eyes |
| Ray tracing | Off | Frame time the headset needs |
| Performance target | Unlocked | A target caps the game below the headset's refresh rate. The mod also skips the game's own frame limiter while the headset is on (not in multiplayer) |

## Update or uninstall

Run `ForzaMotorsportVR-Setup.bat` again and tick the same copy. For a copy
that already has the mod, it asks: **U**ninstall, **R**einstall / update, or
**L**eave it as it is. Uninstall removes only the files the setup placed and
puts back the Steam copy's original graphics settings.

## Use

- Connect your headset and make sure its OpenXR runtime is active, then
  start the game from Steam or the Xbox app.
- **F4**, or both thumbsticks pressed in, opens the VR menu (F10 is
  OFXR-Bridge's own menu; Alt+F4 still closes the game). Settings from an
  earlier version that used F10 move to F4 by themselves; the key can be
  changed on the VR menu's Hotkeys tab.
- **F5** recentres, **F6** sets the home position, **F7** resets it,
  **F8** hides the HUD.
- **Ctrl+Up/Down** raise or lower the seat, **Alt+Up/Down** move it forward
  or back, **Ctrl+Left/Right** move it sideways.
- Frame generation (VR menu, Settings): PureDark AFW needs DLSS on in the
  game; OFXR AER needs a game restart.

If the controller stops working mid-race, another program took the
foreground (Windows sends controller input only to the window in front):
click the game window on the monitor or Alt+Tab back to it.

Logging is off by default. To send a log, set `log = 1` in `forzavr.ini`
in the game folder, play, and send `forzavr.log` from the same folder.

## Build

    cmake -B build -A x64 -DFETCHCONTENT_SOURCE_DIR_OPENXR=<openxr-src> -DFETCHCONTENT_SOURCE_DIR_IMGUI=<imgui-src>
    cmake --build build --config Release --target ForzaMotorsportVR tests

Package: run `make-dist.bat` (or `cmake --build build --config Release
--target dist`). It writes `build/dist/ForzaMotorsportVR` and
`build/dist/ForzaMotorsportVR-<version>.zip`, holding the setup, this README
and a `forzavr.ini` with logging off. It needs PureDark's files in
`THIRD_PARTY/PureDarkAFW` and an OFXR-Bridge 0.4.x release's `ofxr` files in
`THIRD_PARTY/OFXR-Bridge`.

## Support

[ko-fi.com/drowhunter](https://ko-fi.com/drowhunter)

## Licence

GPLv3 (`LICENSE`). PureDark's plugin keeps its own licence
(`THIRD_PARTY/PureDarkAFW`); OFXR-Bridge is GPL-3.0
(`THIRD_PARTY/OFXR-Bridge`).
