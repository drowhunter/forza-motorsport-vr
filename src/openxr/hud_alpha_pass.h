#pragma once

#include <d3d12.h>

namespace fmvr::xr12 {

// Turns the HUD-only backbuffer into something a compositor can blend.
//
// With the HUD split active (hooks/dx12_hud_survey.h) the backbuffer holds
// the game's HUD over black, but its alpha channel is all zero: the game's
// HUD pass does not write alpha (measured, plan-legends.md round 24). So
// alpha has to be invented. The HUD was blended over black, which leaves
// premultiplied colour; this pass keeps that colour and sets alpha from its
// brightness. Bright elements become opaque, dim ones translucent, and the
// HUD's dark backing plates disappear.
//
// One instance, used from the present thread only.
class HudAlphaPass {
public:
    // inverseAlpha: the source carries its own alpha as "scene shows
    // through" (Forza's UI layer); the pass writes 1 - a instead of
    // inventing alpha from brightness.
    explicit HudAlphaPass(bool inverseAlpha = false) : inverseAlpha_(inverseAlpha) {}

    // Records the pass on `list`. `backbuffer` must be in the PRESENT state
    // and is left in it; `target` must be in RENDER_TARGET and is left in it.
    // False if the pass could not be set up (logged once).
    bool Record(ID3D12Device* device, ID3D12GraphicsCommandList* list, ID3D12Resource* backbuffer,
                ID3D12Resource* target, DXGI_FORMAT targetFormat,
                D3D12_RESOURCE_STATES sourceState = D3D12_RESOURCE_STATE_PRESENT);

private:
    bool EnsurePipeline(ID3D12Device* device, DXGI_FORMAT targetFormat);
    bool EnsureCopy(ID3D12Device* device, const D3D12_RESOURCE_DESC& backbufferDesc);

    ID3D12RootSignature* rootSignature_ = nullptr;
    ID3D12PipelineState* pipeline_ = nullptr;
    DXGI_FORMAT pipelineFormat_ = DXGI_FORMAT_UNKNOWN;
    ID3D12DescriptorHeap* srvHeap_ = nullptr;
    ID3D12DescriptorHeap* rtvHeap_ = nullptr;
    // Swapchain buffers are not guaranteed to be usable as shader inputs, so
    // the HUD is sampled from a copy.
    ID3D12Resource* copy_ = nullptr;
    D3D12_RESOURCE_DESC copyDesc_{};
    bool failed_ = false;
    bool inverseAlpha_ = false;
};

}  // namespace fmvr::xr12
