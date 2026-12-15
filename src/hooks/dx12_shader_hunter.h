#pragma once

#include <cstdint>

struct ID3D12Device;
struct ID3D12GraphicsCommandList;
struct ID3D12PipelineState;

namespace fmvr::hooks12 {

// Hides things the game draws, by shader (plan-legends.md round 27).
//
// Every draw uses a pipeline state; each pipeline is identified here by a
// hash of its pixel shader, which is the same from run to run. Draws whose
// pipeline is on the hidden list are dropped. The list is kept in
// forzavr_hidden_shaders.txt next to the DLL.
//
// Finding the right shader is a guessing game played from the overlay: the
// pipelines in use are captured, half of them are hidden, and the user says
// whether the unwanted thing disappeared. Eight or nine answers narrow a few
// hundred pipelines down to one.
bool InstallShaderHunterHooks(ID3D12Device* device);

// From the SetPipelineState detour, on the recording thread.
void ShaderHunterOnSetPipelineState(ID3D12GraphicsCommandList* list, ID3D12PipelineState* pso);

// From the draw detours: true if the draw about to be issued on `list` should
// be dropped. A couple of thread-local reads when nothing is going on.
bool ShaderHunterOnDraw(ID3D12GraphicsCommandList* list, unsigned elements);

// Only pipelines that draw scene geometry are candidates in a hunt: hiding
// the game's final full-screen blit or its HUD would also make "the thing"
// disappear and send the search the wrong way. While a capture is running,
// the OMSetRenderTargets detour reports whether the target just bound on this
// thread is a scene target (a colour target with depth that is not the
// backbuffer).
bool ShaderHunterCapturing();
void ShaderHunterNoteTarget(bool sceneTarget);

// The mod's own drawing (overlay, HUD pass) must never be hidden or counted.
// Hold one of these around it.
struct ShaderHunterExempt {
    ShaderHunterExempt();
    ~ShaderHunterExempt();
};

// --- Overlay controls (present thread) -----------------------------------

struct ShaderHuntStatus {
    int knownPipelines = 0;  // pipelines whose shader hash is known
    int hiddenCount = 0;     // on the permanent list
    bool capturing = false;
    bool hunting = false;
    int remaining = 0;       // candidates still in play
    int hiddenNow = 0;       // of those, how many are being hidden for this question
    bool found = false;      // down to one candidate (and it is currently hidden)
    uint64_t foundHash = 0;
};
ShaderHuntStatus GetShaderHuntStatus();

// Starts a hunt: records for about a second which pipelines are drawing, then
// hides the first half.
void ShaderHuntStart();
// The answer to "did it disappear?".
void ShaderHuntAnswer(bool disappeared);
// Adds the found pipeline to the permanent list and ends the hunt.
void ShaderHuntKeepHidden();
void ShaderHuntCancel();
// Empties the permanent list.
void ShaderHuntUnhideAll();

// Call once per Present (drives the capture timer).
void ShaderHunterOnPresent();

}  // namespace fmvr::hooks12
