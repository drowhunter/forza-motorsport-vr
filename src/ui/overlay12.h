#pragma once

struct IDXGISwapChain;
struct ID3D12Resource;
struct ID3D12CommandQueue;

namespace fmvr::ui12 {

// The in-game settings overlay for the GRID Legends (D3D12) build: Dear ImGui
// drawn straight into the game's backbuffer just before Present, so it shows
// on the monitor and, because the headset picture is a copy of the
// backbuffer, in the headset too.
//
// Toggle with Insert, or by pressing both thumbsticks in. While it is open
// ImGui reads the mouse, keyboard and gamepad; the game still receives them
// as well (input is not blocked).
//
// Call once per frame from the Present hook, before the frame is handed to
// the headset. Initialises itself on first use; does nothing on failure.
void RenderOverlay(IDXGISwapChain* swapChain, ID3D12CommandQueue* queue);

// On track with the HUD lifted out of the picture, the overlay is not drawn
// into the backbuffer (that would make it part of the HUD image and move
// with the HUD panel) but into a texture of its own, which the headset shows
// on a separate panel. Non-null, in the RENDER_TARGET state, if that
// happened for the frame now being presented.
ID3D12Resource* OverlayTexture();
bool CenterPromptActive();

// Call after the frame has been handed to the headset: draws the same overlay
// into the backbuffer as well, so it is also on the monitor. Does nothing
// unless the overlay went to its own texture this frame.
void RenderOverlayForMonitor(IDXGISwapChain* swapChain, ID3D12CommandQueue* queue);

// The render size the mod wants for the headset (render_size and the
// headset's field of view), or false when the game's own size is kept.
bool WantedRenderSize(unsigned* width, unsigned* height);

}  // namespace fmvr::ui12
