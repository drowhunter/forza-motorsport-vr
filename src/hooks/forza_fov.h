#pragma once

namespace fmvr::forza::fov {

// The game's cockpit camera (Camera::CCamDriver) keeps its field of view
// setting at +0x230 (vertical, radians). Each frame it renders that plus a
// fixed offset (7 degrees measured), and the game does not rewrite the stored
// value: one write sticks. Proven by an in-process value hunt and screenshot
// (docs/ENGINE-NOTES.md, "Field of view").
//
// The object is found through its own virtual calls: every slot of its table
// gets a small stub that records `this` and jumps on to the original. No game
// code is changed.
bool Install();
// True once Install found the cockpit camera class.
bool Available();

// From the camera seam, once per tracked frame: makes the cockpit camera
// render `desiredTanHalfVertical`, given the frame's actual projection.
void Adjust(float desiredTanHalfVertical, float renderedTanHalfVertical);

// True when the cockpit camera is the one being rendered this frame: its own
// value matches the frame's projection (or exceeds it only by the game's cap
// after we widened it). Used to go immersive in the cockpit only, not in the
// garage and menus, which also have a 3D main view.
bool CockpitRendered(float renderedTanHalfVertical);

// Puts the game's own value back (menus, other camera views).
void Release();

}  // namespace fmvr::forza::fov
