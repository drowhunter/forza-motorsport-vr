#pragma once

#include <windows.h>

namespace fmvr::hooks12 {

// Virtual window (virtual_window = 1): Forza Motorsport renders at its
// window's client size and takes the shape of its 3D view from it. The game
// is told its window is the render size the headset needs (GetClientRect /
// GetWindowRect in the executable's imports, WM_SIZE in the overlay's window
// procedure) while the real window stays desktop-sized and the swapchain is
// stretched into it. docs/DECISIONS.md 19.
void InstallWindowSpoof();

bool WindowSpoofActive();

// The size the game is told its window's client area is, or false when the
// render size is not known yet (no headset field of view remembered).
bool VirtualClientSize(int* width, int* height);

// The game's main window: a top-level window of this process.
bool IsGameWindow(HWND window);

}  // namespace fmvr::hooks12
