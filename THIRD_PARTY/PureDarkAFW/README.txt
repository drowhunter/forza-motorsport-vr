PureDark AFW - bundled with GridLegendsVR

This folder holds PureDark's PDAFWPlugin.dll ("Alternate Frame Warping")
with its notice (PDAFWPlugin.md), which must stay with it. The plugin is
PureDark's work, not CodiesVR's, is redistributed with PureDark's
permission, and is not covered by CodiesVR's LICENSE.
Source of the binary: https://github.com/PureDark/UEVR/releases
(the integration targets the interface of UEVR_AFW_v1.0-beta.6).

The installer copies this folder into the game folder:
  THIRD_PARTY\PureDarkAFW\PDAFWPlugin.dll
unless a PDAFWPlugin.dll is already there or in the game root, in which case
that one is kept. Uninstalling removes only the copy the installer placed.

AFW is GRID Legends only and defaults off. It needs XeSS on in the game's
graphics settings, alternate-eye rendering and HUD mode Panel or Hidden.
OptiScaler is optional: without it CodiesVR reads XeSS's depth and motion
vectors from the game's libxess.dll; with the CodiesVR OptiScaler build
installed, AFW uses OptiScaler's instead.
