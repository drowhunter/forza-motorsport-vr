#include "openxr/afw_plugin.h"

#include <windows.h>

#include <d3dcompiler.h>

#include <cmath>
#include <cstring>

#include "common/xr_math.h"
#include "common/util/log.h"
#include "common/util/paths.h"

namespace fmvr::xr12 {
namespace {

using namespace afwabi;

constexpr D3D12_RESOURCE_STATES kAllShaderResource =
    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
constexpr DXGI_FORMAT kDepthInputFormat = DXGI_FORMAT_R32_FLOAT;

std::wstring PluginPath() {
    const auto nested = ModuleFile(L"THIRD_PARTY\\PureDarkAFW\\PDAFWPlugin.dll");
    const DWORD attributes = GetFileAttributesW(nested.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY))
        return nested;
    return ModuleFile(L"PDAFWPlugin.dll");  // Existing manual installations.
}

// Copies the depth plane, texel for texel, into whatever is bound.
const char kShader[] = R"hlsl(
#define ROOT_SIGNATURE "DescriptorTable(SRV(t0), visibility = SHADER_VISIBILITY_PIXEL), RootConstants(num32BitConstants=2, b0)"

Texture2D<float> depth : register(t0);
cbuffer Offset : register(b0) { uint2 depthOrigin; };

float4 VsMain(uint id : SV_VertexID) : SV_Position {
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}

float PsMain(float4 position : SV_Position) : SV_Target {
    return depth.Load(int3(uint2(position.xy) + depthOrigin, 0));
}
)hlsl";

ID3DBlob* Compile(const char* entry, const char* target) {
    ID3DBlob* code = nullptr;
    ID3DBlob* errors = nullptr;
    if (FAILED(::D3DCompile(kShader, std::strlen(kShader), "afw_depth", nullptr, nullptr, entry,
                            target, 0, 0, &code, &errors))) {
        GVR_ERROR("afw plugin: shader %s failed: %s", entry,
                  errors != nullptr ? static_cast<const char*>(errors->GetBufferPointer()) : "?");
    }
    if (errors != nullptr) {
        errors->Release();
    }
    return code;
}

D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                                  D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = before;
    barrier.Transition.StateAfter = after;
    return barrier;
}

DXGI_FORMAT DepthSrvFormat(DXGI_FORMAT resource) {
    switch (resource) {
        case DXGI_FORMAT_R32G8X24_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
            return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
        case DXGI_FORMAT_R32_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT:
        case DXGI_FORMAT_R32_FLOAT:
            return DXGI_FORMAT_R32_FLOAT;
        default:
            return DXGI_FORMAT_UNKNOWN;
    }
}

// Calls into the plugin go through these. The plugin is someone else's
// binary: a CPU fault inside it is caught
// and reported instead of taking the game down with it. (No C++ objects with
// destructors may live in a function that uses __try.)
bool GuardedInitDevice(PFN_InitDevice initDevice, const DeviceParams* params,
                       RendererApi** renderer) {
    __try {
        *renderer = initDevice(*params);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool GuardedInitFrameWarp(PFN_InitFrameWarp initFrameWarp, const FrameWarpInitParams* params,
                          EyeFrameBuffers* eyes) {
    __try {
        *eyes = initFrameWarp(*params);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

struct EvaluateCall {
    RendererApi* renderer;
    PFN_EvaluateFrameWarp evaluate;
    int listIndex;
    TextureDesc* setup[3];  // descriptions to set up first, or null
    TextureDesc* colourTarget;
    TextureDesc* colourSource;
    D3D12_BOX colourBox;
    // The warp's input, put together once the descriptions are set up.
    FrameBufferDesc* input;
    TextureDesc* inputDepth;
    TextureDesc* inputVelocity;
    FrameWarpEvaluateParams* params;
};

bool GuardedEvaluate(const EvaluateCall* call) {
    __try {
        ID3D12GraphicsCommandList* list = call->renderer->BeginCommandList(call->listIndex);
        if (list == nullptr) {
            return false;
        }
        for (TextureDesc* desc : call->setup) {
            if (desc != nullptr) {
                call->renderer->SetupTextureDesc(*desc);
            }
        }
        // The rendered eye's picture into the plugin's buffer for that eye,
        // as its hosts do; the warp reads it from there.
        const D3D12_VIEWPORT whole{};
        call->renderer->Crop(list, *call->colourTarget, *call->colourSource, call->colourBox,
                             whole);
        call->input->color = *call->colourTarget;
        call->input->depth = *call->inputDepth;
        call->input->motionVectors = *call->inputVelocity;
        call->params->commandList = list;
        call->evaluate(*call->params);
        call->renderer->EndCommandList(call->listIndex);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// --- matrices, column-major (m[column * 4 + row]) ---------------------------

// Eye view space -> world, metres from `origin`.
void ViewToWorld(Mat4* out, const float* base, const float origin[3], float unitsPerMetre,
                 const XrPosef& eye) {
    using namespace xrmath;
    const float* axes[3] = {base + 0, base + 4, base + 8};  // right, up, backward
    const Mat3 rotation = ToMatrix3(Normalize(eye.orientation));
    for (int column = 0; column < 3; ++column) {
        for (int k = 0; k < 3; ++k) {
            out->m[column * 4 + k] = rotation.m[0 * 3 + column] * axes[0][k] +
                                     rotation.m[1 * 3 + column] * axes[1][k] +
                                     rotation.m[2 * 3 + column] * axes[2][k];
        }
        out->m[column * 4 + 3] = 0.0f;
    }
    for (int k = 0; k < 3; ++k) {
        out->m[12 + k] = (base[12 + k] - origin[k]) / unitsPerMetre +
                         eye.position.x * axes[0][k] + eye.position.y * axes[1][k] +
                         eye.position.z * axes[2][k];
    }
    out->m[15] = 1.0f;
}

// Inverse of a rotation plus translation.
void InvertRigid(Mat4* out, const Mat4& in) {
    for (int column = 0; column < 3; ++column) {
        for (int row = 0; row < 3; ++row) {
            out->m[column * 4 + row] = in.m[row * 4 + column];
        }
        out->m[column * 4 + 3] = 0.0f;
    }
    for (int row = 0; row < 3; ++row) {
        out->m[12 + row] = -(in.m[row * 4 + 0] * in.m[12] + in.m[row * 4 + 1] * in.m[13] +
                             in.m[row * 4 + 2] * in.m[14]);
    }
    out->m[15] = 1.0f;
}

// Symmetric perspective, D3D depth range, reversed: depth 1 at the near
// plane, 0 at the far plane -- the game's own convention, so its depth buffer
// values mean the same thing to the plugin.
void Projection(Mat4* toClip, Mat4* toView, float tanH, float tanV, float nearPlane,
                float farPlane) {
    const float a = nearPlane / (farPlane - nearPlane);
    const float b = nearPlane * farPlane / (farPlane - nearPlane);
    std::memset(toClip->m, 0, sizeof(toClip->m));
    toClip->m[0] = 1.0f / tanH;
    toClip->m[5] = 1.0f / tanV;
    toClip->m[10] = a;      // z' = a * z + b * w
    toClip->m[14] = b;
    toClip->m[11] = -1.0f;  // w' = -z
    std::memset(toView->m, 0, sizeof(toView->m));
    toView->m[0] = tanH;
    toView->m[5] = tanV;
    toView->m[14] = -1.0f;    // z = -w'
    toView->m[11] = 1.0f / b; // w = (z' + a * w') / b
    toView->m[15] = a / b;
}

}  // namespace

const char* AfwPlugin::StatusText() const {
    switch (state_) {
        case State::kUntried:
            return "not loaded yet";
        case State::kMissing:
            return "PDAFWPlugin.dll is missing (see THIRD_PARTY\\PureDarkAFW)";
        case State::kFailed:
            return "the plugin failed (see forzavr.log)";
        case State::kReady:
            return "loaded";
    }
    return "";
}

bool AfwPlugin::Available() {
    const DWORD attributes = GetFileAttributesW(PluginPath().c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

void AfwPlugin::Fail(const char* what) {
    state_ = State::kFailed;
    GVR_ERROR("afw plugin: %s; the plugin is switched off", what);
}

bool AfwPlugin::EnsureLoaded(ID3D12Device* device, ID3D12CommandQueue* queue) {
    if (state_ == State::kReady) {
        return true;
    }
    if (state_ != State::kUntried) {
        return false;
    }
    // Retained for process lifetime: the ABI exposes no shutdown entry point.
    HMODULE module = ::LoadLibraryW(PluginPath().c_str());
    if (module == nullptr) {
        state_ = State::kMissing;
        GVR_INFO("afw plugin: PDAFWPlugin.dll not found next to the mod (error %lu); the plugin "
                 "method is unavailable",
                 ::GetLastError());
        return false;
    }
    const auto initDevice =
        reinterpret_cast<PFN_InitDevice>(::GetProcAddress(module, "InitDevice"));
    initFrameWarp_ =
        reinterpret_cast<PFN_InitFrameWarp>(::GetProcAddress(module, "InitFrameWarp"));
    evaluate_ =
        reinterpret_cast<PFN_EvaluateFrameWarp>(::GetProcAddress(module, "EvaluateFrameWarp"));
    if (initDevice == nullptr || initFrameWarp_ == nullptr || evaluate_ == nullptr) {
        Fail("PDAFWPlugin.dll does not have the three expected exports");
        return false;
    }
    DeviceParams params;
    params.d3d12Device = device;
    params.d3d12Queue = queue;
    RendererApi* renderer = nullptr;
    if (!GuardedInitDevice(initDevice, &params, &renderer)) {
        Fail("InitDevice crashed");
        return false;
    }
    if (renderer == nullptr) {
        // What the stub DLL from the source trees does.
        Fail("InitDevice returned nothing (is this the stub DLL from the source tree?)");
        return false;
    }
    renderer_ = renderer;
    state_ = State::kReady;
    GVR_INFO("afw plugin: PDAFWPlugin.dll loaded and initialised");
    return true;
}

bool AfwPlugin::EnsureDepthPass(ID3D12Device* device) {
    if (pipeline_ != nullptr) {
        return true;
    }
    ID3DBlob* signature = Compile("ROOT_SIGNATURE", "rootsig_1_0");
    ID3DBlob* vs = Compile("VsMain", "vs_5_0");
    ID3DBlob* ps = Compile("PsMain", "ps_5_0");
    bool ok = signature != nullptr && vs != nullptr && ps != nullptr &&
              SUCCEEDED(device->CreateRootSignature(0, signature->GetBufferPointer(),
                                                    signature->GetBufferSize(),
                                                    IID_PPV_ARGS(&rootSignature_)));
    if (ok) {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = rootSignature_;
        desc.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
        desc.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
        desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        desc.SampleMask = 0xFFFFFFFF;
        desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        desc.NumRenderTargets = 1;
        desc.RTVFormats[0] = kDepthInputFormat;
        desc.SampleDesc.Count = 1;
        D3D12_DESCRIPTOR_HEAP_DESC srvDesc{};
        srvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        srvDesc.NumDescriptors = 1;
        srvDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        D3D12_DESCRIPTOR_HEAP_DESC rtvDesc{};
        rtvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        rtvDesc.NumDescriptors = 2;
        ok = SUCCEEDED(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&pipeline_))) &&
             SUCCEEDED(device->CreateDescriptorHeap(&srvDesc, IID_PPV_ARGS(&srvHeap_))) &&
             SUCCEEDED(device->CreateDescriptorHeap(&rtvDesc, IID_PPV_ARGS(&rtvHeap_)));
        rtvIncrement_ = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    }
    if (signature != nullptr) signature->Release();
    if (vs != nullptr) vs->Release();
    if (ps != nullptr) ps->Release();
    return ok;
}

bool AfwPlugin::Prepare(ID3D12Device* device, UINT eyeWidth, UINT eyeHeight,
                        DXGI_FORMAT eyeFormat, UINT renderWidth, UINT renderHeight) {
    if (state_ != State::kReady || eyeWidth == 0 || eyeHeight == 0 || renderWidth == 0 ||
        renderHeight == 0) {
        return false;
    }
    if (eyeWidth != eyeWidth_ || eyeHeight != eyeHeight_ || eyeFormat != eyeFormat_) {
        FrameWarpInitParams params;
        params.eyeWidth = static_cast<int32_t>(eyeWidth);
        params.eyeHeight = static_cast<int32_t>(eyeHeight);
        params.eyeFormat = eyeFormat;
        params.backbufferFormat = eyeFormat;
        EyeFrameBuffers eyes{};
        if (!GuardedInitFrameWarp(initFrameWarp_, &params, &eyes)) {
            Fail("InitFrameWarp crashed");
            return false;
        }
        if (eyes.eyes[0].color.texture == nullptr || eyes.eyes[1].color.texture == nullptr) {
            Fail("InitFrameWarp returned no eye buffers");
            return false;
        }
        eyes_ = eyes;
        for (const auto& eye : eyes_.eyes) {
            const auto texture = eye.color.texture->GetDesc();
            if (texture.Width != eyeWidth || texture.Height != eyeHeight ||
                texture.Format != eyeFormat || texture.DepthOrArraySize != 1 ||
                texture.MipLevels != 1 || texture.SampleDesc.Count != 1 ||
                eye.color.initialState != kAllShaderResource) {
                Fail("plugin returned an unsupported eye buffer layout/state");
                return false;
            }
        }
        eyeWidth_ = eyeWidth;
        eyeHeight_ = eyeHeight;
        eyeFormat_ = eyeFormat;
        const D3D12_RESOURCE_DESC colour = eyes.eyes[0].color.texture->GetDesc();
        GVR_INFO("afw plugin: eye buffers %ux%u (asked for format %d): colour %llux%u format %d, "
                 "initial state 0x%X",
                 eyeWidth, eyeHeight, static_cast<int>(eyeFormat),
                 static_cast<unsigned long long>(colour.Width), colour.Height,
                 static_cast<int>(colour.Format),
                 static_cast<unsigned>(eyes.eyes[0].color.initialState));
    }
    if (!EnsureDepthPass(device)) {
        Fail("could not set up the depth copy");
        return false;
    }
    if (depthInputs_[0] == nullptr || renderWidth != renderWidth_ ||
        renderHeight != renderHeight_) {
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = renderWidth;
        desc.Height = renderHeight;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.Format = kDepthInputFormat;
        desc.SampleDesc.Count = 1;
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtvHeap_->GetCPUDescriptorHandleForHeapStart();
        for (int eye = 0; eye < 2; ++eye) {
            if (depthInputs_[eye]) depthInputs_[eye]->Release();
            depthInputs_[eye] = nullptr;
            depthDesc_[eye] = TextureDesc{};
            if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                       kAllShaderResource, nullptr,
                                                       IID_PPV_ARGS(&depthInputs_[eye])))) {
                Fail("could not create the depth input textures");
                return false;
            }
            device->CreateRenderTargetView(depthInputs_[eye], nullptr, rtv);
            rtv.ptr += rtvIncrement_;
        }
        renderWidth_ = renderWidth;
        renderHeight_ = renderHeight;
    }
    return true;
}

bool AfwPlugin::RecordInputs(ID3D12Device* device, ID3D12GraphicsCommandList* list,
                             const Frame& frame) {
    const DXGI_FORMAT depthFormat = DepthSrvFormat(frame.depth->GetDesc().Format);
    if (state_ != State::kReady || depthFormat == DXGI_FORMAT_UNKNOWN ||
        depthInputs_[frame.eye] == nullptr) {
        return false;
    }
    ID3D12Resource* target = depthInputs_[frame.eye];
    D3D12_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = depthFormat;
    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    view.Texture2D.MipLevels = 1;
    device->CreateShaderResourceView(frame.depth, &view,
                                     srvHeap_->GetCPUDescriptorHandleForHeapStart());

    D3D12_RESOURCE_BARRIER before[4] = {
        Transition(frame.scene, D3D12_RESOURCE_STATE_COPY_DEST, kAllShaderResource),
        Transition(frame.depth, D3D12_RESOURCE_STATE_COPY_DEST,
                   D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE),
        Transition(target, kAllShaderResource, D3D12_RESOURCE_STATE_RENDER_TARGET),
        Transition(frame.velocity, D3D12_RESOURCE_STATE_COPY_DEST, kAllShaderResource)};
    list->ResourceBarrier(4, before);

    D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtvHeap_->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += static_cast<SIZE_T>(frame.eye) * rtvIncrement_;
    const D3D12_VIEWPORT viewport{0.0f, 0.0f, static_cast<float>(renderWidth_),
                                  static_cast<float>(renderHeight_), 0.0f, 1.0f};
    const D3D12_RECT scissor{0, 0, static_cast<LONG>(renderWidth_),
                             static_cast<LONG>(renderHeight_)};
    list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &scissor);
    list->SetGraphicsRootSignature(rootSignature_);
    list->SetPipelineState(pipeline_);
    list->SetDescriptorHeaps(1, &srvHeap_);
    list->SetGraphicsRootDescriptorTable(0, srvHeap_->GetGPUDescriptorHandleForHeapStart());
    const UINT origin[] = {frame.depthX, frame.depthY};
    list->SetGraphicsRoot32BitConstants(1, 2, origin, 0);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->DrawInstanced(3, 1, 0, 0);

    D3D12_RESOURCE_BARRIER after[2] = {
        Transition(frame.depth, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                   D3D12_RESOURCE_STATE_COPY_DEST),
        Transition(target, D3D12_RESOURCE_STATE_RENDER_TARGET, kAllShaderResource)};
    list->ResourceBarrier(2, after);
    return true;
}

void AfwPlugin::RecordRestore(ID3D12GraphicsCommandList* list, const Frame& frame) {
    const D3D12_RESOURCE_BARRIER barriers[] = {
        Transition(frame.scene, kAllShaderResource, D3D12_RESOURCE_STATE_COPY_DEST),
        Transition(frame.velocity, kAllShaderResource, D3D12_RESOURCE_STATE_COPY_DEST)};
    list->ResourceBarrier(2, barriers);
}

ID3D12Resource* AfwPlugin::Evaluate(const Frame& frame) {
    if (state_ != State::kReady) {
        return nullptr;
    }
    const int eye = frame.eye;
    const int other = eye ^ 1;
    EvaluateCall call{};
    call.renderer = renderer_;
    call.evaluate = evaluate_;
    call.listIndex = frame.listIndex;

    // Textures of ours are described to the plugin once per texture.
    if (sceneDesc_.texture != frame.scene) {
        sceneRetained_ = frame.scene;
        sceneDesc_ = TextureDesc{};
        sceneDesc_.texture = frame.scene;
        sceneDesc_.initialState = kAllShaderResource;
        call.setup[0] = &sceneDesc_;
    }
    if (depthDesc_[eye].texture != depthInputs_[eye]) {
        depthDesc_[eye] = TextureDesc{};
        depthDesc_[eye].texture = depthInputs_[eye];
        depthDesc_[eye].initialState = kAllShaderResource;
        call.setup[1] = &depthDesc_[eye];
    }
    if (velocityDesc_[eye].texture != frame.velocity) {
        velocityRetained_[eye] = frame.velocity;
        velocityDesc_[eye] = TextureDesc{};
        velocityDesc_[eye].texture = frame.velocity;
        velocityDesc_[eye].initialState = kAllShaderResource;
        call.setup[2] = &velocityDesc_[eye];
    }

    call.colourTarget = &eyes_.eyes[eye].color;
    call.colourSource = &sceneDesc_;
    call.colourBox = D3D12_BOX{0, 0, 0, eyeWidth_, eyeHeight_, 1};

    call.input = &input_;
    call.inputDepth = &depthDesc_[eye];
    call.inputVelocity = &velocityDesc_[eye];
    camera_ = frame.camera;

    FrameWarpEvaluateParams params;
    params.inEyeFrameBuffer = &input_;
    params.isHudlessColor = true;
    // The game does not know its frames alternate between the eyes: what it
    // calls the previous frame was rendered for the other eye.
    params.motionVectorType = kMotionFromOtherEye;
    // The vectors are in pixels of the render size; the plugin wants pixels
    // of the eye picture.
    params.motionScale[0] = frame.motionScaleX;
    params.motionScale[1] = frame.motionScaleY;
    params.clearBeforeWarping = frame.reset;
    params.mode = static_cast<FrameWarpMode>(frame.mode);
    params.eye = eye == 0 ? kEyeLeft : kEyeRight;
    params.cameraData = &camera_;
    params.ignoreMotionThreshold = frame.ignoreMotionThreshold;
    params.debug = frame.debug;
    call.params = &params;

    const bool ok = GuardedEvaluate(&call);
    if (!ok) {
        Fail("a call into the plugin crashed");
        return nullptr;
    }
    if (!loggedFirstFrame_) {
        loggedFirstFrame_ = true;
        GVR_INFO("afw plugin: first frame done. mode %d, eye %d, motion scale (%g, %g), render "
                 "%ux%u, eye %ux%u; view slots: scene %d, depth %d, velocity %d",
                 frame.mode, eye, params.motionScale[0], params.motionScale[1], renderWidth_,
                 renderHeight_, eyeWidth_, eyeHeight_, sceneDesc_.srvPosition,
                 depthDesc_[eye].srvPosition, velocityDesc_[eye].srvPosition);
    }
    return eyes_.eyes[other].color.texture;
}

void AfwPlugin::FillCamera(CameraData* out, const float* base, const float origin[3],
                           float unitsPerMetre, const XrPosef& renderedEye,
                           const XrPosef& otherEye, float tanHalfHorizontal,
                           float tanHalfVertical, float nearPlane, float farPlane) {
    ViewToWorld(&out->srcViewToWorld, base, origin, unitsPerMetre, renderedEye);
    InvertRigid(&out->srcWorldToView, out->srcViewToWorld);
    ViewToWorld(&out->destViewToWorld, base, origin, unitsPerMetre, otherEye);
    InvertRigid(&out->destWorldToView, out->destViewToWorld);
    // Both eyes are rendered with the same symmetric frustum. Planes in metres.
    Projection(&out->srcViewToClip, &out->srcClipToView, tanHalfHorizontal, tanHalfVertical,
               nearPlane / unitsPerMetre, farPlane / unitsPerMetre);
    out->destViewToClip = out->srcViewToClip;
    out->destClipToView = out->srcClipToView;
    // The `cam` set is for the plugin's own UI placement, which is not used:
    // the HUD has its own layer. Left as identity.
    out->camWorldToView = out->camViewToWorld = out->camViewToClip = out->camClipToView = Mat4{};
}

}  // namespace fmvr::xr12
