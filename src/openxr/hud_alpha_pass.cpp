#include "openxr/hud_alpha_pass.h"

#include <d3dcompiler.h>

#include <cstring>

#include "common/util/log.h"

namespace fmvr::xr12 {
namespace {

// A full-screen triangle; alpha from brightness. The backbuffer holds
// display-encoded colour, so when the target is an sRGB format (which encodes
// on write) the colour is decoded first.
const char kShader[] = R"hlsl(
#define ROOT_SIGNATURE "DescriptorTable(SRV(t0), visibility = SHADER_VISIBILITY_PIXEL), StaticSampler(s0, filter = FILTER_MIN_MAG_MIP_POINT, addressU = TEXTURE_ADDRESS_CLAMP, addressV = TEXTURE_ADDRESS_CLAMP, visibility = SHADER_VISIBILITY_PIXEL)"

Texture2D hud : register(t0);
SamplerState pointSampler : register(s0);

struct VsOut {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

VsOut VsMain(uint id : SV_VertexID) {
    VsOut o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.position = float4(o.uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return o;
}

float4 PsMain(VsOut i) : SV_Target {
#ifdef LINEAR_ALPHA
    // Forza's race HUD, drawn into a cleared RGBA16F texture: linear colour,
    // premultiplied by the blend, and its own alpha.
    float4 t = hud.SampleLevel(pointSampler, i.uv, 0);
    float3 c = saturate(t.rgb);
    float a = saturate(t.a);
#ifndef SRGB_TARGET
    c = pow(c, 1.0 / 2.2);
#endif
    return float4(c, a);
#else
#ifdef INVERSE_ALPHA
    // Forza's UI layer: colour premultiplied, alpha = how much of the scene
    // shows through (final = scene * a + colour).
    float4 t = hud.SampleLevel(pointSampler, i.uv, 0);
    float3 c = t.rgb;
    float a = 1.0 - t.a;
#else
    float3 c = hud.SampleLevel(pointSampler, i.uv, 0).rgb;
    float a = saturate(max(c.r, max(c.g, c.b)) * 4.0);
#endif
#ifdef SRGB_TARGET
    c = pow(c, 2.2);
#endif
    return float4(c, a);
#endif
}
)hlsl";

bool IsSrgb(DXGI_FORMAT format) {
    return format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
}

ID3DBlob* Compile(const char* entry, const char* target, bool srgb,
                  HudAlphaPass::Source source = HudAlphaPass::Source::kBrightness) {
    const char* mode = source == HudAlphaPass::Source::kInverseAlpha  ? "INVERSE_ALPHA"
                       : source == HudAlphaPass::Source::kLinearAlpha ? "LINEAR_ALPHA"
                                                                      : "BRIGHTNESS_ALPHA";
    const D3D_SHADER_MACRO macros[] = {{srgb ? "SRGB_TARGET" : "LINEAR_TARGET", "1"},
                                       {mode, "1"},
                                       {nullptr, nullptr}};
    ID3DBlob* code = nullptr;
    ID3DBlob* errors = nullptr;
    if (FAILED(::D3DCompile(kShader, std::strlen(kShader), "hud_alpha", macros, nullptr, entry,
                            target, 0, 0, &code, &errors))) {
        GVR_ERROR("hud alpha pass: shader %s failed: %s", entry,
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

}  // namespace

bool HudAlphaPass::EnsurePipeline(ID3D12Device* device, DXGI_FORMAT targetFormat) {
    if (pipeline_ != nullptr && pipelineFormat_ == targetFormat) {
        return true;
    }

    if (rootSignature_ == nullptr) {
        // The root signature is compiled from the HLSL string by the shader
        // compiler: D3D12SerializeRootSignature lives in d3d12.dll, which in
        // this process is this very DLL, and is deliberately not linked.
        ID3DBlob* blob = Compile("ROOT_SIGNATURE", "rootsig_1_0", false);
        if (blob == nullptr ||
            FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                               IID_PPV_ARGS(&rootSignature_)))) {
            if (blob != nullptr) blob->Release();
            return false;
        }
        blob->Release();

        D3D12_DESCRIPTOR_HEAP_DESC srvDesc{};
        srvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        srvDesc.NumDescriptors = 1;
        srvDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        D3D12_DESCRIPTOR_HEAP_DESC rtvDesc{};
        rtvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        rtvDesc.NumDescriptors = 1;
        if (FAILED(device->CreateDescriptorHeap(&srvDesc, IID_PPV_ARGS(&srvHeap_))) ||
            FAILED(device->CreateDescriptorHeap(&rtvDesc, IID_PPV_ARGS(&rtvHeap_)))) {
            return false;
        }
    }

    ID3DBlob* vs = Compile("VsMain", "vs_5_0", IsSrgb(targetFormat));
    ID3DBlob* ps = Compile("PsMain", "ps_5_0", IsSrgb(targetFormat), source_);
    bool ok = false;
    if (vs != nullptr && ps != nullptr) {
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
        desc.RTVFormats[0] = targetFormat;
        desc.SampleDesc.Count = 1;
        if (pipeline_ != nullptr) {
            pipeline_->Release();
            pipeline_ = nullptr;
        }
        ok = SUCCEEDED(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&pipeline_)));
        pipelineFormat_ = targetFormat;
    }
    if (vs != nullptr) vs->Release();
    if (ps != nullptr) ps->Release();
    return ok;
}

bool HudAlphaPass::EnsureCopy(ID3D12Device* device, const D3D12_RESOURCE_DESC& backbufferDesc) {
    if (copy_ != nullptr && copyDesc_.Width == backbufferDesc.Width &&
        copyDesc_.Height == backbufferDesc.Height && copyDesc_.Format == backbufferDesc.Format) {
        return true;
    }
    // A previous copy may still be referenced by a frame in flight; it is
    // leaked rather than released under the GPU (resizes are rare).
    copy_ = nullptr;
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc = backbufferDesc;
    desc.Flags = D3D12_RESOURCE_FLAG_NONE;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                               D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                               IID_PPV_ARGS(&copy_)))) {
        return false;
    }
    copyDesc_ = backbufferDesc;
    device->CreateShaderResourceView(copy_, nullptr,
                                     srvHeap_->GetCPUDescriptorHandleForHeapStart());
    return true;
}

bool HudAlphaPass::Record(ID3D12Device* device, ID3D12GraphicsCommandList* list,
                          ID3D12Resource* backbuffer, ID3D12Resource* target,
                          DXGI_FORMAT targetFormat, D3D12_RESOURCE_STATES sourceState) {
    if (failed_) {
        return false;
    }
    const D3D12_RESOURCE_DESC desc = backbuffer->GetDesc();
    if (!EnsurePipeline(device, targetFormat) || !EnsureCopy(device, desc)) {
        failed_ = true;
        GVR_ERROR("hud alpha pass: setup failed; the HUD panel will not be shown");
        return false;
    }

    D3D12_RESOURCE_BARRIER barrier =
        Transition(backbuffer, sourceState, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->ResourceBarrier(1, &barrier);
    list->CopyResource(copy_, backbuffer);
    D3D12_RESOURCE_BARRIER afterCopy[2] = {
        Transition(backbuffer, D3D12_RESOURCE_STATE_COPY_SOURCE, sourceState),
        Transition(copy_, D3D12_RESOURCE_STATE_COPY_DEST,
                   D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)};
    list->ResourceBarrier(2, afterCopy);

    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtvHeap_->GetCPUDescriptorHandleForHeapStart();
    D3D12_RENDER_TARGET_VIEW_DESC rtvDesc{};
    rtvDesc.Format = targetFormat;  // the runtime's texture may be typeless
    rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    device->CreateRenderTargetView(target, &rtvDesc, rtv);

    const D3D12_VIEWPORT viewport{0.0f, 0.0f, static_cast<float>(desc.Width),
                                  static_cast<float>(desc.Height), 0.0f, 1.0f};
    const D3D12_RECT scissor{0, 0, static_cast<LONG>(desc.Width), static_cast<LONG>(desc.Height)};
    list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &scissor);
    list->SetGraphicsRootSignature(rootSignature_);
    list->SetPipelineState(pipeline_);
    list->SetDescriptorHeaps(1, &srvHeap_);
    list->SetGraphicsRootDescriptorTable(0, srvHeap_->GetGPUDescriptorHandleForHeapStart());
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->DrawInstanced(3, 1, 0, 0);

    barrier = Transition(copy_, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                         D3D12_RESOURCE_STATE_COPY_DEST);
    list->ResourceBarrier(1, &barrier);
    return true;
}

}  // namespace fmvr::xr12
