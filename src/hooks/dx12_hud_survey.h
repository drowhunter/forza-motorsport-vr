#pragma once

struct ID3D12Device;
struct ID3D12GraphicsCommandList;
struct IDXGISwapChain;

namespace fmvr::hooks12 {

// Investigation tool (plan-legends.md round 24): where in the frame does the
// game draw its HUD? To lift the HUD out of the picture and place it in the
// world, the mod needs a moment at which the backbuffer holds the finished 3D
// scene but no HUD yet.
//
// On request, records one frame: every render target each command list
// binds, how many draws go to it, and each individual draw that goes to the
// swapchain's backbuffer; then writes the lot to forzavr.log. Costs one atomic
// load per draw call when idle.
bool InstallHudSurveyHooks(ID3D12Device* device);

// HUD split (round 24, built on what the survey found): every frame the game
// draws the finished 3D scene to the backbuffer with one full-screen
// triangle, then a separate command list binds the backbuffer again (with a
// depth buffer) and draws the HUD or menus over it. When a split is wanted,
// that second bind is intercepted on the game's own command list: the
// backbuffer -- scene only at that point -- is copied to a texture of ours
// and then cleared to transparent, so by Present it holds just the HUD.
//
// Returns the scene texture (in COPY_DEST state) if the frame now being
// presented was split, else null. Call once per Present, after
// HudSurveyOnPresent.
//
// `fullScreenUi` is set when the game's UI pass bound the backbuffer more than
// once in that frame. A race HUD binds it once; full-screen UI (menus, and by
// the same token the pause menu) draws a background, blurs it through small
// targets and binds the backbuffer again.
void* TakeSplitSceneTexture(bool* fullScreenUi);

// Forza: the race HUD the game drew this frame, redirected out of the
// picture into a texture of ours (RGBA16F, linear, premultiplied, real
// alpha; RENDER_TARGET state, leave it there), or null. The backbuffer then
// holds the scene alone. Call once per Present, after HudSurveyOnPresent.
void* TakeHudTexture();

// Records a clear of the texture TakeHudTexture returned into `list`, which
// the caller executes on the game's queue after it has read the texture.
// Every taken texture must be cleared once: the next frame's HUD is drawn
// over it otherwise. False (nothing recorded) for any other texture.
bool ClearHudTexture(ID3D12GraphicsCommandList* list, void* texture);

// Developer: next draw-skipping probe (see dx12_hud_survey.cpp).
void CycleHudProbe();

// Asks for a survey of the frame after next. Safe from any thread.
void RequestHudSurvey();

// Call from the Present hook: tells the survey which resources are
// backbuffers and marks the frame boundary.
void HudSurveyOnPresent(IDXGISwapChain* swapChain);

}  // namespace fmvr::hooks12
