# ForzaMotorsportVR

An OpenXR VR mod for Forza Motorsport (2023, Steam). Work in progress: see
`docs/STATUS.md`.

Built from the GridLegendsVR mod: the same in-headset menu, recentring
(Home / End, left stick click and hold), alternate-eye stereo or mono
rendering, and optional PureDark AFW frame warping fed from the game's own
DLSS inputs.

Install (when released): copy `dxgi.dll` and `PDAFWPlugin.dll` next to
`forza_steamworks_release_final.exe`. An existing `dxgi.dll` (ReShade) must be
renamed first; the installer will do this.

Licence: GPLv3 (`LICENSE`). PureDark's plugin keeps its own licence
(`THIRD_PARTY/PureDarkAFW`).
