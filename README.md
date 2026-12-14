# ForzaMotorsportVR

An OpenXR VR mod for Forza Motorsport (2023, Steam). Work in progress: see
`docs/STATUS.md`.

Built from the GridLegendsVR mod: the same in-headset menu, recentring
(Home / End, left stick click and hold), alternate-eye stereo or mono
rendering, and optional PureDark AFW frame warping fed from the game's own
DLSS inputs, or OFXR-Bridge AER frame generation.

Install: run `ForzaMotorsportVR-Setup.bat` from the package (game closed).
It finds the game, copies `dxgi.dll` next to
`forza_steamworks_release_final.exe`, PureDark AFW to
`THIRD_PARTY\PureDarkAFW` and OFXR-Bridge to `OFXR`. An existing
`dxgi.dll` (ReShade) is kept as `dxgi.dll.fmvr-original` and put back when
you run the setup again to uninstall.

Package: run `make-dist.bat` (or `cmake --build build --config Release --target dist`).
It writes `build/dist/ForzaMotorsportVR` and `ForzaMotorsportVR-<version>.zip`,
with the setup and a `forzavr.ini` that has logging off. It needs
PureDark's files in `THIRD_PARTY/PureDarkAFW` and an OFXR-Bridge 0.4.x
release's `ofxr` files in `THIRD_PARTY/OFXR-Bridge`).

Licence: GPLv3 (`LICENSE`). PureDark's plugin keeps its own licence
(`THIRD_PARTY/PureDarkAFW`); OFXR-Bridge is GPL-3.0 (`THIRD_PARTY/OFXR-Bridge`).
