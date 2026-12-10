#pragma once

#include <d3d12.h>

#include <cstdint>

// The binary interface of PureDark's PDAFWPlugin.dll (Alternate Frame
// Warping), as far as this mod uses it.
//
// Written out here from the interface the plugin's hosts are built against
// (PDAFWPlugin.h on the `AFW` branch of PureDark/UEVR, the revision of
// 2026-08-13, which is what the DLL in UEVR_AFW_v1.0-beta.6 was built with).
// It is NOT a copy of that header: only the layouts and the call order that
// have to match, under names of our own, with no glm and nothing put in the
// global namespace. The older header on REFramework's RE9AFW branch has
// different layouts and does not match this.
//
// Layouts were checked field by field against the original with a compiler
// (sizeof / offsetof); the static_asserts below pin the results.
namespace fmvr::afwabi {

struct DeviceParams {
    void* d3d11Device = nullptr;
    void* d3d11Context = nullptr;
    ID3D12Device* d3d12Device = nullptr;
    ID3D12CommandQueue* d3d12Queue = nullptr;
    void* dxgiAdapter = nullptr;
};

struct FrameWarpInitParams {
    int32_t eyeWidth = 0;
    int32_t eyeHeight = 0;
    DXGI_FORMAT eyeFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
    DXGI_FORMAT backbufferFormat = DXGI_FORMAT_R10G10B10A2_UNORM;
};

enum EyeIndex : int32_t { kEyeLeft = 0, kEyeRight = 1 };
enum FrameWarpMode : int32_t {
    kModeNone = 0,
    kModeAlternateEye = 1,
    kModePreviousFrame = 2,
    kModeCombined = 3
};
enum ImageType : int32_t { kImage = 0, kDepth = 1 };
// What the motion vectors point at.
enum MotionVectorType : int32_t {
    kMotionSameEye = 0,      // this eye now -> this eye's last frame
    kMotionFromOtherEye = 1, // this eye now -> the other eye's last frame
    kMotionObjectOnly = 2    // object motion only
};
enum BlendType : int32_t { kNoBlend = 0 };
constexpr uint32_t kShadingRate1x1 = (1u << 3) | 1u;

// The plugin's handle for a texture. One the plugin made comes back filled
// in; for one of ours, set `texture` and `initialState` and call
// SetupTextureDesc once.
struct TextureDesc {
    ImageType type = kImage;
    ID3D12Resource* texture = nullptr;
    int32_t srvPosition = -1;
    int32_t uavPosition = -1;
    D3D12_GPU_DESCRIPTOR_HANDLE shaderResourceView{0};
    D3D12_GPU_DESCRIPTOR_HANDLE unorderedAccessView{0};
    D3D12_CPU_DESCRIPTOR_HANDLE renderTargetOrDepthView{0};
    D3D12_RESOURCE_STATES initialState = D3D12_RESOURCE_STATE_COMMON;
};

struct FrameBufferDesc {
    TextureDesc color;
    TextureDesc depth;
    TextureDesc motionVectors;
};

struct EyeFrameBuffers {
    FrameBufferDesc eyes[2];
};

// Column-major, column vectors, as glm::mat4: m[column * 4 + row].
struct Mat4 {
    float m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
};

// View space is right-handed, looking down -Z; world units are metres; the
// projection is D3D's 0..1 depth range, reversed (near = 1).
struct CameraData {
    // The eye to make.
    Mat4 destWorldToView, destViewToWorld, destViewToClip, destClipToView;
    // The eye that was rendered.
    Mat4 srcWorldToView, srcViewToWorld, srcViewToClip, srcClipToView;
    // The game's own camera, for the plugin's UI placement; unused here.
    Mat4 camWorldToView, camViewToWorld, camViewToClip, camClipToView;
};

struct FrameWarpEvaluateParams {
    void* commandList = nullptr;
    FrameBufferDesc* inEyeFrameBuffer = nullptr;
    FrameBufferDesc* outEyeFrameBuffer = nullptr;
    TextureDesc* inUiColorAlpha = nullptr;
    float uiScale[2] = {1.0f, 1.0f};
    float uiPosition[3] = {0.0f, 0.0f, -1.0f};
    // Motion-vector texel value -> pixels of the eye picture.
    float motionScale[2] = {0.0f, 0.0f};
    FrameWarpMode mode = kModeCombined;
    EyeIndex eye = kEyeLeft;  // the eye that was rendered
    CameraData* cameraData = nullptr;
    bool clearBeforeWarping = false;
    float ignoreMotionThreshold = 2.5f;  // pixels
    bool isHudlessColor = true;
    MotionVectorType motionVectorType = kMotionSameEye;
    bool debug = false;
    bool isFoveated = false;
    RECT foveatedArea{};
    TextureDesc* inUeVelocityBuffer = nullptr;
    bool useUint64 = false;
    uint32_t shadingRate = kShadingRate1x1;
    float reserved[12] = {};
};

// The helper interface InitDevice returns. Only the entries this mod calls
// are spelled out; the rest keep their places in the virtual table.
struct __declspec(novtable) RendererApi {
    virtual ID3D12GraphicsCommandList* BeginCommandList(int index) = 0;  // 0
    virtual void EndCommandList(int index) = 0;                           // 1
    virtual void Unused02() = 0;
    virtual void Unused03() = 0;
    virtual void Unused04() = 0;
    virtual void Unused05() = 0;
    virtual void Unused06() = 0;
    virtual void Unused07() = 0;
    virtual void Unused08() = 0;
    virtual void Unused09() = 0;
    virtual void Unused10() = 0;
    virtual void Unused11() = 0;
    virtual void Unused12() = 0;
    virtual void Unused13() = 0;
    virtual void SetupTextureDesc(TextureDesc& desc) = 0;                 // 14
    virtual void Unused15() = 0;
    virtual void Unused16() = 0;
    virtual void Unused17() = 0;
    virtual void Unused18() = 0;
    virtual void Unused19() = 0;
    virtual void Unused20() = 0;
    virtual void Unused21() = 0;
    virtual void Unused22() = 0;
    virtual void Unused23() = 0;
    virtual void Unused24() = 0;
    virtual void Unused25() = 0;
    virtual void Unused26() = 0;
    // A part of `source` drawn into `destination`. An all-zero box or
    // viewport means the whole of it.
    virtual void Crop(ID3D12GraphicsCommandList* list, TextureDesc& destination,
                      TextureDesc& source, D3D12_BOX sourceBox, D3D12_VIEWPORT viewport) = 0;  // 27
};

// The three exports.
using PFN_InitDevice = RendererApi*(__stdcall*)(DeviceParams params);
using PFN_InitFrameWarp = EyeFrameBuffers(__stdcall*)(FrameWarpInitParams params);
using PFN_EvaluateFrameWarp = void(__stdcall*)(FrameWarpEvaluateParams& params);

static_assert(sizeof(DeviceParams) == 40);
static_assert(sizeof(FrameWarpInitParams) == 16);
static_assert(sizeof(TextureDesc) == 56);
static_assert(offsetof(TextureDesc, texture) == 8);
static_assert(offsetof(TextureDesc, shaderResourceView) == 24);
static_assert(offsetof(TextureDesc, initialState) == 48);
static_assert(sizeof(EyeFrameBuffers) == 336);
static_assert(sizeof(CameraData) == 768);
static_assert(sizeof(FrameWarpEvaluateParams) == 184);
static_assert(offsetof(FrameWarpEvaluateParams, motionScale) == 52);
static_assert(offsetof(FrameWarpEvaluateParams, cameraData) == 72);
static_assert(offsetof(FrameWarpEvaluateParams, motionVectorType) == 92);
static_assert(offsetof(FrameWarpEvaluateParams, foveatedArea) == 100);
static_assert(offsetof(FrameWarpEvaluateParams, inUeVelocityBuffer) == 120);
static_assert(offsetof(FrameWarpEvaluateParams, shadingRate) == 132);

}  // namespace fmvr::afwabi
