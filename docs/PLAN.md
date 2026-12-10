# Plan (current milestone: M1 / M3)

- [ ] [S] `vrmod.py check`; stage `build/Release/forza/dxgi.dll` into the game folder.
- [ ] [S] Launch, confirm `forzavr.log`: proxy, factory, swapchain on a DIRECT queue, Present.
- [ ] [S] Check the raw Streamline dumps against the `sl::Constants` / `ResourceTag` offsets.
- [ ] [S] `camera_probe = 1` in `forzavr.ini`, Free Play race, cockpit view: read the probe log.
- [ ] [S] `camera_probe = 44` then `40`, developer keys on, F7 held: screenshot diff.
- [ ] [S] Work out the matrix convention from the logged matrices.
- [ ] Find the settings file (Process Monitor-free: log `CreateFileW` from the DLL).
- [ ] Adapt the installer for `dxgi.dll` and the user's ReShade.
