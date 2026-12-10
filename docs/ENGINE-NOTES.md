# Engine notes: Forza Motorsport (ForzaTech, 2023)

Measured facts only, each with how it was verified. [S] = without headset.

## Executable

- `forza_steamworks_release_final.exe`, Steam build 18920732, v1.859.7102.0
  (same hash as the earlier attempt's pinned build). [S] hash
- DX12 with the Agility SDK (`d3d12core.dll` in the folder). Imports
  `d3d12.dll` by ordinal 101 plus two names, `dxgi.dll` `CreateDXGIFactory1/2`.
  Non-standard `.xbld` section (GDK). [S] pefile
- Streamline 2.2.1 (`sl.interposer.dll` and friends, 2.2.1.0), loaded at run
  time; the exe imports `GetProcAddress` / `LoadLibrary*` from KERNEL32. [S]
- Some code bodies are encrypted on disk (incoherent disassembly), e.g. real
  CPresentationCamera slots 41 and 45 and every CPresentationCameraDeferred
  body. [S] capstone
- A `dxgi.dll` proxy loads in this game (the user's ReShade, and the earlier
  attempt's proxy). [from earlier attempt's logs, not re-measured]
- Cheat Engine and RenderDoc each made the game exit. [earlier attempt]

## Camera (static, unproven at run time)

RTTI census (`build/camera_census.txt`, `tools/rtti_census`), RVAs:

| Class | vtable RVA | object offset |
|---|---|---|
| CPresentationCamera | +0x0469DEE8 | 0 |
| CPresentationCameraDeferred | +0x046A2958 | 0 |
| CPresentationCameraDeferred (IPresentationCamera) | +0x046A2980 | 0x10 |
| Camera::CCamCockpit | +0x03D51D48 | 0 |
| Camera::CCamDriver | +0x03D52BA8 | 0 |
| Camera::ICamera | +0x03D11B28 | 0 |
| CPresentationView | +0x0469C0B8 | 0 |
| TrackPresentation11 | +0x046BCA78 | 0 |

- CPresentationCameraDeferred records commands as `CParams1IPresentationCamera<Name>`
  objects (size 0x50, vtable with only a destructor): SetViewTransform,
  SetViewTransformAndReframe, SetProjectionTransform,
  SetReverseDepthProjectionTransform, SetCameraTransform,
  SetCameraTransformFromView, SetFOV, SetZClip, ... [S] RTTI names
- The real CPresentationCamera table has 75 slots; the deferred interface table
  has 72 and lines up with it slot for slot. [S]
- Matrix setters / getters (rcx = camera, rdx = 4x4 float matrix): [S] disassembly

| Slot | RVA | Does | Guess from command order |
|---|---|---|---|
| 40 | +0x1033660 | copy to +0x20..0x5F, byte +0x2E0 = 1 | SetViewTransform |
| 41 | +0x1033740 | encrypted on disk | SetViewTransformAndReframe |
| 42 | +0x1030F70 | copy to +0x60 | SetProjectionTransform |
| 43 | +0x10316D0 | copy to +0xA0 | SetReverseDepthProjectionTransform |
| 44 | +0x102BF50 | copy to +0xE0 | SetCameraTransform |
| 45 | +0x102C030 | encrypted on disk | SetCameraTransformFromView |
| 46-49 | +0x1020750, +0x101FD20, +0x1020130, +0x101E7C0 | read +0x20 / +0x60 / +0xA0 / +0xE0 | getters |

- Matrix convention (row / column vectors, handedness, units) unknown.
- The earlier attempt saw cockpit look work natively for the front ±90°, then
  switch to a camera without the cockpit.
