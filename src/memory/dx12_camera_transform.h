#pragma once

namespace fmvr::mem {

// Callbacks for the two inline hooks in hooks/dx12_camera_transform_hook.cpp.
// Both run on the render thread, once per camera command, for every camera
// proxy the engine has; they act only on the main view (the .cpp explains how
// it is told apart).

// Immediately before the engine applies `matrix` to a view. `matrix` is the
// command's 4x4 world matrix: rows 0-2 are the camera's right / up / backward
// axes in world space (unit length; the camera looks down minus row 2), row 3
// is its position with w = 1. Whatever is left there is what gets rendered.
//
// On track this composes one eye of the headset onto the main view (eyes
// alternate frame by frame; see openxr/xr_head_tracker.h). In the menus the
// camera is left alone.
void OnCameraTransform(float* matrix, void* viewHolder);

// Immediately before the engine copies `params` (a physical-camera
// description: film size, focal length, near/far) into a view. On track this
// widens the main view's field of view to the headset's.
void OnCameraProjection(float* params, void* viewHolder);

// Test inputs for use without a headset, each active while its key is held:
// F1 leans 0.3 m right, F2 looks 30 degrees left, F3 looks 20 degrees up, F4
// forces a 90 x 90 degree field of view. Home recentres the headset. Polls
// the keys and logs changes; call once a frame from anywhere.
void PollCameraTransformTestKey();

// The held test inputs as of the last poll: bit 0 lean right, 1 look left,
// 2 look up, 3 wide field of view.
unsigned CameraTestKeys();

}  // namespace fmvr::mem
