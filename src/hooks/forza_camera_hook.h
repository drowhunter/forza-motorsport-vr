#pragma once

namespace fmvr::forza {

// Where the head pose meets Forza Motorsport's camera.
//
// GridLegendsVR hooked the engine's own "set camera transform" command
// (memory/dx12_camera_transform.h, OnCameraTransform): a 4x4 world matrix,
// rows right / up / backward / position, composed with the eye pose before
// the renderer used it, so culling and every derived buffer followed.
// The same callback is the target here. What is still missing is the Forza
// site that calls it: no camera seam has been proven yet (docs/STATUS.md,
// docs/ENGINE-NOTES.md "Camera"). Until one is, the mod runs the headset as
// a virtual screen: the whole game on a flat panel, with the overlay,
// recentring and every UI setting working, but no head-tracked cockpit.
//
// InstallCameraHook() does the read-only groundwork for the hunt: it finds
// the vtables of the presentation-camera classes the earlier attempt named
// (Camera::CCamCockpit, CPresentationCamera, ...) through RTTI and logs
// them with their RVAs. Returns true only once a proven seam is installed.
bool InstallCameraHook();
void RemoveCameraHook();

// True once a proven camera seam is installed (head tracking on track).
bool CameraHookActive();

}  // namespace fmvr::forza
