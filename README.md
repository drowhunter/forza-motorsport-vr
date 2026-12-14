# ForzaMotorsportVR

An OpenXR VR mod for Forza Motorsport (2023, Steam). Work in progress: see
`docs/STATUS.md`.

Built from the GridLegendsVR mod: the same in-headset menu, recentring
(Home / End, left stick click and hold), alternate-eye stereo or mono
rendering, and optional PureDark AFW frame warping fed from the game's own
DLSS inputs, or OFXR-Bridge AER frame generation.

Install (when released): copy `dxgi.dll` and `PDAFWPlugin.dll` next to
`forza_steamworks_release_final.exe`. An existing `dxgi.dll` (ReShade) must be
renamed first; the installer will do this.

For OFXR AER, put OFXR-Bridge 0.4.x's layer DLL, its notices and
`support/ofxr/ofxr_explicit.json` in a `CodiesVR_OFXR` folder beside
`dxgi.dll` (`THIRD_PARTY/OFXR-Bridge/README.txt`).

Licence: GPLv3 (`LICENSE`). PureDark's plugin keeps its own licence
(`THIRD_PARTY/PureDarkAFW`); OFXR-Bridge is GPL-3.0 (`THIRD_PARTY/OFXR-Bridge`).
