#pragma once

#include <d3d12.h>
#include <openxr/openxr.h>
#include <wrl/client.h>

#include "openxr/afw_plugin_abi.h"

namespace fmvr::xr12 {

// Host side of PureDark's PDAFWPlugin.dll (plan-afw.md, "The plugin route").
//
// The plugin makes the eye the game did not render this frame from the one it
// did, given that eye's colour, depth and motion vectors and both eyes'
// camera matrices. It is an optional, separately obtained file: this class
// loads PDAFWPlugin.dll from the folder this mod is in if it is there, and
// reports plainly if it is not. Nothing of the plugin is built into the mod.
//
// Per frame, in this order:
//   1. Prepare        -- (re)creates the plugin's eye buffers and our depth
//                        inputs when a size changes;
//   2. RecordInputs   -- on a command list of ours: makes the scene picture
//                        readable and extracts the depth plane;
//   3. Evaluate       -- the plugin's own command list: colour into its eye
//                        buffer, the warp, submit; returns the other eye;
//   4. RecordRestore  -- on a command list of ours: puts the scene picture
//                        back in the state the HUD split expects.
//
// One instance, used from the present thread only.
class AfwPlugin {
public:
    enum class State { kUntried, kMissing, kFailed, kReady };

    struct Frame {
        int eye = 0;  // the eye the game rendered: 0 left, 1 right
        // The finished scene without HUD, eye-sized, in COPY_DEST.
        ID3D12Resource* scene = nullptr;
        // Our depth copy, in COPY_DEST; active rectangle starts at depthX/Y.
        ID3D12Resource* depth = nullptr;
        // Cropped motion vectors, in COPY_DEST; motionScale converts to output pixels.
        ID3D12Resource* velocity = nullptr;
        UINT renderWidth = 0;
        UINT renderHeight = 0;
        UINT depthX = 0;
        UINT depthY = 0;
        float motionScaleX = 1;
        float motionScaleY = 1;
        bool reset = false;
        afwabi::CameraData camera;
        int mode = afwabi::kModeCombined;
        float ignoreMotionThreshold = 2.5f;
        bool debug = false;
        int listIndex = 0;  // which of the plugin's command lists to use
    };

    State state() const { return state_; }
    // One line for the overlay.
    const char* StatusText() const;
    static bool Available();
    bool EnsureLoaded(ID3D12Device* device, ID3D12CommandQueue* queue);
    bool Prepare(ID3D12Device* device, UINT eyeWidth, UINT eyeHeight, DXGI_FORMAT eyeFormat,
                 UINT renderWidth, UINT renderHeight);
    bool RecordInputs(ID3D12Device* device, ID3D12GraphicsCommandList* list, const Frame& frame);
    // The texture holding the other eye, eye-sized, in the all-shader-resource
    // state; null if the plugin failed (restart required).
    ID3D12Resource* Evaluate(const Frame& frame);
    void RecordRestore(ID3D12GraphicsCommandList* list, const Frame& frame);

    // Camera matrices for the plugin. `base` is the game's camera matrix
    // before the eye was added (rows: right, up, backward, position; game
    // units); the poses are the two eyes in that camera's space, metres.
    // `origin` is a fixed point of the game world to measure from, so that
    // the numbers stay small.
    static void FillCamera(afwabi::CameraData* out, const float* base, const float origin[3],
                           float unitsPerMetre, const XrPosef& renderedEye,
                           const XrPosef& otherEye, float tanHalfHorizontal,
                           float tanHalfVertical, float nearPlane, float farPlane);

private:
    bool EnsureDepthPass(ID3D12Device* device);
    void Fail(const char* what);

    State state_ = State::kUntried;
    afwabi::RendererApi* renderer_ = nullptr;
    afwabi::PFN_InitFrameWarp initFrameWarp_ = nullptr;
    afwabi::PFN_EvaluateFrameWarp evaluate_ = nullptr;

    afwabi::EyeFrameBuffers eyes_{};
    UINT eyeWidth_ = 0;
    UINT eyeHeight_ = 0;
    DXGI_FORMAT eyeFormat_ = DXGI_FORMAT_UNKNOWN;

    // Inputs as the plugin sees them.
    afwabi::TextureDesc sceneDesc_;
    afwabi::TextureDesc depthDesc_[2];
    afwabi::TextureDesc velocityDesc_[2];
    Microsoft::WRL::ComPtr<ID3D12Resource> sceneRetained_;
    Microsoft::WRL::ComPtr<ID3D12Resource> velocityRetained_[2];
    afwabi::FrameBufferDesc input_;
    afwabi::CameraData camera_;

    // The depth plane of the game's depth-stencil buffer, as a plain 32-bit
    // float texture of the render size, one per eye.
    ID3D12Resource* depthInputs_[2] = {nullptr, nullptr};
    UINT renderWidth_ = 0;
    UINT renderHeight_ = 0;
    ID3D12RootSignature* rootSignature_ = nullptr;
    ID3D12PipelineState* pipeline_ = nullptr;
    ID3D12DescriptorHeap* srvHeap_ = nullptr;
    ID3D12DescriptorHeap* rtvHeap_ = nullptr;
    UINT rtvIncrement_ = 0;
    bool loggedFirstFrame_ = false;
};

}  // namespace fmvr::xr12
