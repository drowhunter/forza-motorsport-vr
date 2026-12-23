# Headset tests

One round at a time; yes / no answers.

## Round 1 (2026-12-11, LucidXR)

Start the game normally (dxgi.dll is in the game folder). Cockpit view is
already selected in the game's settings. Free Play > Quick Event, any car.

1. On track, does looking around in the headset look around the cockpit
   (the car stays put, your head moves)?
2. Is left / right / up / down the right way round?
3. Does leaning (moving your head sideways) move your viewpoint the right way?
4. Does the world look 3D (stereo), and the right way round?
5. Does Home / the left stick click recentre?
6. In the main menus, is the picture flat or does it follow your head?
   (Known: menus currently follow the head.)
7. Does the picture ever drop back to a flat screen for ~10 s while driving?
8. Does the overlay menu (F10) open, and does the game stay running?

Answers: 1 something off, car warps / rotates looking left-right, picture
strange; 2 yes; 3 yes; 4 yes but warped; 5 yes; 6 flat but often becomes very
large and follows the head; 7 not while driving; 8 yes. Cause of 1, 4: FOV
mismatch (game 72 degrees vertical, headset 90). Cause of 6: garage camera
taken as the cockpit.

## Round 2, first try (2026-12-11 16:02, LucidXR)

- [H] The race did not go immersive: the game stayed on a virtual screen.
  Cause [S]: the game rendered 5120x1440 (the window resize did not hold on
  the single ultrawide) and the main-view test rejected that aspect.
- [H] Pad buttons reached the game while the overlay was open (the game
  reads Windows.Gaming.Input, not XInput).
- Request: menu screen distance default 1.4 m.

## Round 2 (ready again)

Same start as round 1 (cockpit view, Free Play > Quick Event).

1. On track, does the world now keep its shape when you look around (no
   warping, no stretching)?
2. Does the cockpit look the right size (steering wheel, your hands)?
3. Is the picture filled to the edges of the lenses, or are there black
   borders? Where?
4. In the garage / main menus, is the picture a flat screen that stays put?
5. In the pause menu during a race, what do you see? (Known: still head
   tracked.)
6. Is the picture sharp now, or still jagged / shimmering on edges (fences,
   the cockpit frame)? The game now renders about 3540 x 2880 for your
   headset instead of 1920 x 1080. If still jagged: set Render mode to
   mono in the overlay and say whether that changes it (TAA and alternate
   eyes).
7. Frame rate: smooth, or stutters?
8. With the overlay open (F10 or the pad shortcut), do pad buttons and
   sticks still move anything in the game?
9. Anything else that looks wrong?

Note: the game now runs in a window larger than your monitor; that is
expected.

Afterwards, please send `forzavr.log` from the game folder.

## Round 3 (2026-12-12, after headset run 5)

Only one controller connected. Cockpit view, Free Play > Quick Event.

1. Open the overlay (F10 or the pad shortcut). Does the D-pad move the
   highlight, A change things, and LB / RB change tab?
2. With the overlay open, does anything you press on the pad reach the
   game (camera change on RB, throttle, steering)?
3. Pause during a race (Start). Is the pause menu a flat screen in front of
   you that stays put when you turn your head? Resume: back to the
   head-tracked cockpit?
4. With DLSS on in the game's video options and Render mode "Alternate
   eye", is the AFW (PureDark) checkbox available? If you turn it on, how
   does it look and feel?
5. Is the picture sharp at your pixels-per-degree setting?
6. Did the game ever freeze when you pressed F10?

Afterwards, please send `forzavr.log` from the game folder.

## Round 4 (2026-12-13, after headset run 7)

1. Race for 30 minutes or more. Does the frame rate stay steady?
2. Race and Free Play into Fujimi Kaido: is the loading screen ever head
   locked now? (Head tracking may start a few seconds late at the start.)
3. Settings tab: do the Seat Forward / Back, Up / Down, Right / Left
   buttons move your view the right way, 1 cm a click?
4. With the game in front: do Ctrl+Up / Ctrl+Down, Ctrl+Right / Ctrl+Left
   and Alt+Up / Alt+Down do the same? Does the game also react to them?
5. In a race, with HUD mode "panel": is the HUD gone from the
   head-locked corners and shown on a panel in front of you instead?
6. Do the HUD width, distance and height sliders move and resize that
   panel? Which values do you like (they will become the defaults)?
7. HUD mode "hidden": is the race HUD gone completely? Pause menu still
   readable on the menu screen?

Afterwards, please send `forzavr.log` from the game folder (written only
with `log = 1` in forzavr.ini, set for these tests).

Answers (2026-12-13, run 8): 1 yes so far; 2 no (not head locked);
3 yes; 4 yes, and the game ignores the hotkeys; 5 yes; 6 yes, values 0.64 m distance, 1.34 m width,
0.06 m height (now the defaults); 7 yes.

## Round 5 (2026-12-14, OFXR AER)

VR menu: Frame generation > OFXR AER, then restart the game. Turn off the
runtime's motion smoothing.

1. In a race: does the picture look smooth when you turn your head and
   when the car moves fast? Any doubled edges or wobble, and where
   (windscreen, mirrors, HUD panel)?
2. Is the stereo depth still right (no eye strain, cockpit at the right
   distance)?
3. Pause and menus: still a steady flat screen?
4. Compared with Frame generation off: smoother, the same, or worse?

Afterwards, please send `forzavr.log` from the game folder.

Also in round 5 (AFW, needs DLSS on in the game's video options): VR menu
Frame generation > AFW. Does the menu say "active"? In a race, does the
other eye look right (no doubled or smeared edges around the A-pillars,
mirrors and wheel)? Smoother than Frame generation off?

Answers (2026-12-14, run 9, Virtual Desktop): AFW broken, depth never
lined up at any near-plane setting (fixed [S], round 6); OFXR AER looked
good, no stutter, HUD still flickers (mildly); black bar at the bottom of
the view.

## Round 6 (2026-12-14, after run 9)

Set "AFW depth near plane" back to the left end ("from DLSS"); the ini has
been reset to 0.

1. AFW (DLSS on, Frame generation > AFW): does the other eye now line up
   (wheel, A-pillars, mirrors, no ghost)? Smoother than off?
2. Is the black bar at the bottom gone? Is there a thin dark edge at the
   top and bottom instead, and does it bother you? (VR menu > Settings >
   "Centre the view vertically" turns it off to compare.)
3. OFXR AER: does the HUD still flicker or dim (the speedometer dial's
   see-through backing going lighter or darker)? It should be gone. Does
   the whole HUD ever blink off? Please send forzavr.log right after the
   race either way.

Answers (2026-12-14):
1. [H] Much better; objects within about 1 m of the face are not perfect
   (a little ugly, tolerable).
2. [H] Mostly gone; tolerable.
3. [H] Flicker gone. The race log was overwritten by a later test launch,
   so the HUD drop-out reasons from that race were not read.

If the controller stops working mid-race: click the game window on the monitor
(or Alt+Tab to it), then send `forzavr.log`; the "focus:" line names the program
that took the foreground.

## Round 7 (2026-12-14, Game Pass copy)

Install with the new package's setup, ticking the Game Pass copy (and Steam
too, to update it). In the game's video settings set windowed and motion
blur off. Set `log = 1` in `D:\XboxGames\Forza Motorsport\Content\forzavr.ini`.

1. Game Pass: start from the Xbox app. Is the cockpit head-tracked in
   stereo, as in the Steam copy? Menus on the virtual screen?
2. Do AFW and OFXR AER work there as in the Steam copy?
3. Send `forzavr.log` from the Content folder.

Answers, first try (2026-12-14): 1. stayed on the virtual screen in races,
flicking into VR about every 20 s; pause menu large and head-locked; DLSS
720p -> 1080p, blurry. Cause: the game's own resolution was 1920x1080.

Round 7b: the mod now sets the Game Pass copy's resolution itself (its
settings file was found). Restart the game, then race again:
1. Immersive in the cockpit, no flicking back to the screen?
2. Pause menu on the big virtual screen as on Steam?
3. Sharp, with the VR menu showing DLSS output at the render size?

Answers, round 7b (2026-12-14): in a race VR only while paused, flat
screen while driving. Cause: the pause check (ENGINE-NOTES, Game Pass).
Fixed and checked in xrsim.

Round 7c (Game Pass): restart the game, then race:
1. Head-tracked VR while driving, no switching to the flat screen?
2. Pause menu on the virtual screen, back to VR on resume?
3. Sharp picture (VR menu: DLSS output at the render size)?

Answers, rounds 7b and 7c (2026-12-14, Game Pass, headset): stays in VR
while driving, pause menu on the virtual screen and back to VR on resume,
sharp picture: yes to all three in both rounds.

## Run 10: 0.1.4, loading and rewind

User report on 0.1.3 (2026-12-22, Steam): the track was visible in VR
behind the loading screen; after a rewind the picture went to the flat
screen until the race was resumed. Fixed in 0.1.4, checked in xrsim.

1. Load a race: loading screen on the virtual screen, black round it, all
   the way to the pre-race menu?
2. Rewind: still in VR while "Resume From Here" is shown?
3. Pause and resume, and Restart Race: as expected?

Answer (2026-12-22): the user tested 0.1.4 in the headset and reported no
problems (no per-question answers).
