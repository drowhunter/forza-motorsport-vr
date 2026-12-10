// A copy-only test double, not an implementation of PureDark's warping.
#include "afw_test_api.h"
#include <wrl/client.h>
#include <array>

using namespace fmvr::afwabi;
using Microsoft::WRL::ComPtr;
namespace {
constexpr auto kSrv = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
                      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
ComPtr<ID3D12Device> device;
ComPtr<ID3D12CommandQueue> queue;
EyeFrameBuffers eyes;
std::array<ComPtr<ID3D12Resource>, 2> textures;
AfwTestFrame last;

void Transition(ID3D12GraphicsCommandList* list, ID3D12Resource* resource,
                D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
    list->ResourceBarrier(1, &barrier);
}
class Renderer final : public RendererApi {
public:
    std::array<ComPtr<ID3D12CommandAllocator>, 3> allocators;
    std::array<ComPtr<ID3D12GraphicsCommandList>, 3> lists;
    ID3D12GraphicsCommandList* BeginCommandList(int index) override {
        if (index < 0 || index >= 3 || FAILED(allocators[index]->Reset()) ||
            FAILED(lists[index]->Reset(allocators[index].Get(), nullptr))) return nullptr;
        return lists[index].Get();
    }
    void EndCommandList(int index) override {
        if (FAILED(lists[index]->Close())) return;
        ID3D12CommandList* submitted[] = {lists[index].Get()};
        queue->ExecuteCommandLists(1, submitted);
    }
#define UNUSED(n) void Unused##n() override {}
    UNUSED(02) UNUSED(03) UNUSED(04) UNUSED(05) UNUSED(06) UNUSED(07)
    UNUSED(08) UNUSED(09) UNUSED(10) UNUSED(11) UNUSED(12) UNUSED(13)
    void SetupTextureDesc(TextureDesc&) override {}
    UNUSED(15) UNUSED(16) UNUSED(17) UNUSED(18) UNUSED(19) UNUSED(20)
    UNUSED(21) UNUSED(22) UNUSED(23) UNUSED(24) UNUSED(25) UNUSED(26)
#undef UNUSED
    void Crop(ID3D12GraphicsCommandList* list, TextureDesc& dest, TextureDesc& src,
               D3D12_BOX, D3D12_VIEWPORT) override {
        Transition(list, src.texture, kSrv, D3D12_RESOURCE_STATE_COPY_SOURCE);
        Transition(list, dest.texture, kSrv, D3D12_RESOURCE_STATE_COPY_DEST);
        list->CopyResource(dest.texture, src.texture);
        Transition(list, src.texture, D3D12_RESOURCE_STATE_COPY_SOURCE, kSrv);
        Transition(list, dest.texture, D3D12_RESOURCE_STATE_COPY_DEST, kSrv);
    }
} renderer;
}

extern "C" __declspec(dllexport) RendererApi* __stdcall InitDevice(DeviceParams params) {
    device = params.d3d12Device;
    queue = params.d3d12Queue;
    if (!device || !queue) return nullptr;
    for (int index = 0; index < 3; ++index) {
        if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                IID_PPV_ARGS(&renderer.allocators[index]))) ||
            FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                renderer.allocators[index].Get(), nullptr, IID_PPV_ARGS(&renderer.lists[index]))) ||
            FAILED(renderer.lists[index]->Close())) return nullptr;
    }
    return &renderer;
}

extern "C" __declspec(dllexport) EyeFrameBuffers __stdcall InitFrameWarp(FrameWarpInitParams p) {
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = p.eyeWidth;
    desc.Height = p.eyeHeight;
    desc.Format = p.eyeFormat;
    desc.DepthOrArraySize = desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    for (int eye = 0; eye < 2; ++eye) {
        textures[eye].Reset();
        if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                kSrv, nullptr, IID_PPV_ARGS(&textures[eye])))) return {};
        eyes.eyes[eye].color.texture = textures[eye].Get();
        eyes.eyes[eye].color.initialState = kSrv;
    }
    return eyes;
}

extern "C" __declspec(dllexport) void __stdcall EvaluateFrameWarp(FrameWarpEvaluateParams& p) {
    last.params = p;
    last.camera = *p.cameraData;
    last.inputs = *p.inEyeFrameBuffer;
    ++last.calls;
    auto* list = static_cast<ID3D12GraphicsCommandList*>(p.commandList);
    renderer.Crop(list, eyes.eyes[p.eye ^ 1].color, p.inEyeFrameBuffer->color, {}, {});
}

extern "C" __declspec(dllexport) const AfwTestFrame* __cdecl AfwTestGetLastFrame() {
    return &last;
}
