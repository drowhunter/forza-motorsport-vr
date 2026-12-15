# Roadmap

| Milestone | Gate | State |
|---|---|---|
| M1 Injection | Game starts with the proxy and logs Present + direct queue [S] | **done** |
| M2 Virtual screen | Game on a panel in the headset, overlay usable [H] | written |
| M3 Camera seam | Held test key moves the picture (screenshot diff) [S] | **done** (slot 40) |
| M4 Head-tracked cockpit | Pose composed at the seam, recenter works [H] | [S] in xrsim; [H] pending |
| M5 Stereo | AFR and mono modes, FOV from the headset [H] | - |
| M6 HUD | Corners / panel / hidden split of Forza's UI pass [S][H] | - |
| M7 AFW | DLSS guides captured, AFW warps [S][H] | capture written |
| M8 Ship | Installer (keeps ReShade dxgi), README, settings file forced [S] | - |

## Backlog (parked)

- **Main menu car looks pixelated** (reported 2026-12-13, headset run 8,
  after a race and back to Home). xrsim at 4608x3696: the menu UI reaches
  the headset sharp, but the game renders the 3D car behind it at a much
  lower resolution, before any race as well as after. Suspected: the game's
  Dynamic Render Quality (Ultra) / Dynamic frame rate lowering quality at
  this render size. Not yet checked: whether a lower render size in the
  overlay or fixed quality settings make it sharp. [S][H]
