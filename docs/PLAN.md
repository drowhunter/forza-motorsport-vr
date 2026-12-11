# Plan (current milestone: M4 head-tracked cockpit)

- [x] [S] Proxy loads, Present + DIRECT queue logged.
- [x] [S] Bisect the silent exit: XInput inline patch. Off by default.
- [x] [S] Probe CPresentationCamera setters; slot 40 proven by screenshot diff.
- [x] [S] Convention: left-handed, +Z forward; Z-mirror the OpenXR pose.
- [x] [S] Main view by `+0x174` / `+0x178`; seam composes the eye pose.
- [x] [S] xrsim head yaw / pitch / lean move the picture the right way.
- [x] [S] Race / menu flag: CCamDriver rendered (garage and menus stay flat).
- [x] [S] Drop-outs were menu camera changes; gone with the cockpit flag.
- [x] [S] FOV: CCamDriver +0x230 widened to the headset; eye clipped to rendered.
- [ ] [S] HUD / UI split; pause menu on the virtual screen.
- [ ] [S] Render size / aspect closer to the headset's (code in place, DECISIONS 13; needs a run).
- [ ] [S] Input blocking without inline patches.
- [ ] [S] Check Streamline struct layouts from the raw dumps; AFW camera base.
- [x] [H] Headset round 1.
- [ ] [H] Headset round 2.
