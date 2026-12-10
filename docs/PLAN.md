# Plan (current milestone: M4 head-tracked cockpit)

- [x] [S] Proxy loads, Present + DIRECT queue logged.
- [x] [S] Bisect the silent exit: XInput inline patch. Off by default.
- [x] [S] Probe CPresentationCamera setters; slot 40 proven by screenshot diff.
- [x] [S] Convention: left-handed, +Z forward; Z-mirror the OpenXR pose.
- [x] [S] Main view by `+0x174` / `+0x178`; seam composes the eye pose.
- [x] [S] xrsim head yaw / pitch / lean move the picture the right way.
- [ ] [S] Race / menu flag (menus should stay on the virtual screen).
- [ ] [S] Cause of the ~9.5 s immersive drop-outs.
- [ ] [S] FOV: projection seam or the game's Custom Camera FOV.
- [ ] [S] Input blocking without inline patches.
- [ ] [S] Check Streamline struct layouts from the raw dumps; AFW camera base.
- [ ] [H] Headset round 1.
