#pragma once

namespace fmvr::forza {

// Where the head pose meets Forza Motorsport's camera.
//
// The seam is CPresentationCamera's vtable slot 40, which receives the world-
// to-view matrix of every presentation camera once per frame (row vectors,
// left-handed, camera looking down +Z). For the main view (picked by the
// camera's own aspect / FOV fields) the headset eye pose, mirrored in Z, is
// composed into that matrix before the game stores it, so culling and every
// derived pass follow. Proven by screenshot difference and with xrsim
// (docs/ENGINE-NOTES.md, "Camera seam").
//
// The tables are found through RTTI at start-up (no RVAs). camera_probe in
// forzavr.ini adds logging of slots 40-44, object dumps (Delete) and test-pose
// routing (Insert); camera_seam = 0 turns the seam off (virtual screen only).
bool InstallCameraHook();
void RemoveCameraHook();

// True once the camera seam is installed (head tracking on track).
bool CameraHookActive();

// Once a frame (from Present): switches the headset between the immersive
// view and the virtual screen as the game's main 3D view comes and goes.
void Tick();

}  // namespace fmvr::forza
