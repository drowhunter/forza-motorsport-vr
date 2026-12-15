#include <windows.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <vector>

#include "integrations/afw_inputs.h"
#include "openxr/afw_plugin.h"
#include "afw_test_api.h"

using Microsoft::WRL::ComPtr;
using fmvr::afw::Inputs;
using fmvr::xr12::AfwPlugin;
constexpr auto kSrv = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
                      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
constexpr auto kInputState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

void Require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}
void Check(HRESULT result) {
    if (FAILED(result)) {
        char message[80];
        std::snprintf(message, sizeof(message), "D3D12 failed: 0x%08lx", result);
        throw std::runtime_error(message);
    }
}
void Transition(ID3D12GraphicsCommandList* list, ID3D12Resource* resource,
                D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    if (before == after) return;
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
    list->ResourceBarrier(1, &barrier);
}

struct Gpu {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue, other;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    ComPtr<ID3D12InfoQueue> messages;
    HANDLE event = nullptr;
    UINT64 serial = 0;

    Gpu() {
        ComPtr<ID3D12Debug> debug;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) debug->EnableDebugLayer();
        ComPtr<IDXGIFactory4> factory;
        ComPtr<IDXGIAdapter> adapter;
        Check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
        Check(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)));
        Check(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)));
        D3D12_COMMAND_QUEUE_DESC desc{};
        Check(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue)));
        Check(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&other)));
        Check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                             IID_PPV_ARGS(&allocator)));
        Check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(),
                                        nullptr, IID_PPV_ARGS(&list)));
        Check(list->Close());
        Check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
        device.As(&messages);
        event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        Require(event != nullptr, "event creation failed");
    }
    ~Gpu() { if (event) CloseHandle(event); }
    void Wait(ID3D12CommandQueue* on = nullptr) {
        if (!on) on = queue.Get();
        Check(on->Signal(fence.Get(), ++serial));
        Check(fence->SetEventOnCompletion(serial, event));
        Require(WaitForSingleObject(event, 5000) == WAIT_OBJECT_0, "GPU timeout");
    }
    void Begin() {
        Check(allocator->Reset());
        Check(list->Reset(allocator.Get(), nullptr));
    }
    void Execute(Inputs* inputs = nullptr, ID3D12CommandQueue* on = nullptr) {
        if (!on) on = queue.Get();
        Check(list->Close());
        ID3D12CommandList* lists[] = {list.Get()};
        on->ExecuteCommandLists(1, lists);
        if (inputs) inputs->Submitted(on, 1, lists);
        Wait(on);
    }
    ComPtr<ID3D12Resource> Buffer(UINT64 size, D3D12_HEAP_TYPE type) {
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = type;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Width = size;
        desc.Height = 1;
        desc.DepthOrArraySize = desc.MipLevels = 1;
        desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ComPtr<ID3D12Resource> result;
        Check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
            type == D3D12_HEAP_TYPE_UPLOAD ? D3D12_RESOURCE_STATE_GENERIC_READ
                                         : D3D12_RESOURCE_STATE_COPY_DEST,
            nullptr, IID_PPV_ARGS(&result)));
        return result;
    }
    ComPtr<ID3D12Resource> Texture(UINT width, UINT height, DXGI_FORMAT format,
                                  D3D12_RESOURCE_STATES rest = kInputState,
                                  bool depthStencil = false) {
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = width;
        desc.Height = height;
        desc.Format = format;
        desc.DepthOrArraySize = desc.MipLevels = 1;
        desc.SampleDesc.Count = 1;
        if (depthStencil) desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        ComPtr<ID3D12Resource> result;
        Check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, rest,
                                               nullptr, IID_PPV_ARGS(&result)));
        return result;
    }
    void Upload(ID3D12Resource* texture, bool depth, D3D12_RESOURCE_STATES rest = kInputState) {
        const auto desc = texture->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
        UINT64 bytes = 0;
        device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &bytes);
        auto upload = Buffer(bytes, D3D12_HEAP_TYPE_UPLOAD);
        void* data = nullptr;
        Check(upload->Map(0, nullptr, &data));
        std::memset(data, 0, static_cast<size_t>(bytes));
        for (UINT y = 0; y < desc.Height; ++y) {
            auto* row = static_cast<unsigned char*>(data) + footprint.Offset +
                        y * footprint.Footprint.RowPitch;
            for (UINT x = 0; x < desc.Width; ++x) {
                if (depth) {
                    const float value = static_cast<float>(y * desc.Width + x) / 1000.0f;
                    std::memcpy(row + x * 4, &value, 4);
                } else {
                    const uint32_t value = 0xff000000u | (y * 100 + x);
                    std::memcpy(row + x * 4, &value, 4);
                }
            }
        }
        upload->Unmap(0, nullptr);
        Begin();
        Transition(list.Get(), texture, rest, D3D12_RESOURCE_STATE_COPY_DEST);
        D3D12_TEXTURE_COPY_LOCATION from{}, to{};
        from.pResource = upload.Get();
        from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        from.PlacedFootprint = footprint;
        to.pResource = texture;
        to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
        Transition(list.Get(), texture, D3D12_RESOURCE_STATE_COPY_DEST, rest);
        Execute();
    }
    std::vector<uint32_t> Read(ID3D12Resource* texture, D3D12_RESOURCE_STATES rest) {
        const auto desc = texture->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
        UINT64 bytes = 0;
        device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &bytes);
        auto readback = Buffer(bytes, D3D12_HEAP_TYPE_READBACK);
        Begin();
        Transition(list.Get(), texture, rest, D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION from{}, to{};
        from.pResource = texture;
        from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        to.pResource = readback.Get();
        to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        to.PlacedFootprint = footprint;
        list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
        Transition(list.Get(), texture, D3D12_RESOURCE_STATE_COPY_SOURCE, rest);
        Execute();
        void* data = nullptr;
        Check(readback->Map(0, nullptr, &data));
        std::vector<uint32_t> result(static_cast<size_t>(desc.Width * desc.Height));
        for (UINT y = 0; y < desc.Height; ++y)
            std::memcpy(result.data() + y * desc.Width,
                static_cast<unsigned char*>(data) + footprint.Offset +
                    y * footprint.Footprint.RowPitch, static_cast<size_t>(desc.Width * 4));
        readback->Unmap(0, nullptr);
        return result;
    }
    void NoErrors() {
        if (!messages) return;
        for (UINT64 index = 0; index < messages->GetNumStoredMessages(); ++index) {
            SIZE_T bytes = 0;
            Check(messages->GetMessage(index, nullptr, &bytes));
            std::vector<unsigned char> storage(bytes);
            auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
            Check(messages->GetMessage(index, message, &bytes));
            if (message->Severity <= D3D12_MESSAGE_SEVERITY_ERROR) {
                std::fprintf(stderr, "%s\n", message->pDescription);
                Require(false, "D3D12 debug-layer error");
            }
        }
    }
};

void CheckIdentity(const fmvr::afwabi::Mat4& a, const fmvr::afwabi::Mat4& b) {
    for (int row = 0; row < 4; ++row)
        for (int col = 0; col < 4; ++col) {
            float value = 0;
            for (int k = 0; k < 4; ++k) value += a.m[k * 4 + row] * b.m[col * 4 + k];
            Require(std::fabs(value - (row == col ? 1.0f : 0.0f)) < 1e-4f,
                    "camera matrix inverse mismatch");
        }
}

int main() {
    try {
        Gpu gpu;
        Require(fmvr::afw::SupportedGame(2440510) && !fmvr::afw::SupportedGame(1307710) &&
                !fmvr::afw::SupportedGame(703860) && !fmvr::afw::SupportedGame(421020),
                "AFW game gate is not Forza Motorsport only");
        auto depth = gpu.Texture(12, 10, DXGI_FORMAT_R32_FLOAT);
        auto motion = gpu.Texture(12, 10, DXGI_FORMAT_R16G16_FLOAT);
        auto color = gpu.Texture(12, 10, DXGI_FORMAT_R8G8B8A8_UNORM);
        auto scene = gpu.Texture(8, 6, DXGI_FORMAT_R8G8B8A8_UNORM,
                                  D3D12_RESOURCE_STATE_COPY_DEST);
        gpu.Upload(depth.Get(), true);
        gpu.Upload(motion.Get(), false);
        gpu.Upload(scene.Get(), false, D3D12_RESOURCE_STATE_COPY_DEST);
        fmvr::guides::Guides guides;
        guides.commandList = gpu.list.Get();
        guides.depth = depth.Get();
        guides.motion = motion.Get();
        guides.color = color.Get();
        guides.context = 42;
        guides.initFlags = 2;
        guides.renderWidth = 4; guides.renderHeight = 3;
        guides.outputWidth = 8; guides.outputHeight = 6;
        guides.depthX = 2; guides.depthY = 1;
        guides.motionX = 3; guides.motionY = 2;
        guides.motionScaleX = 1.5f; guides.motionScaleY = -2.0f;
        fmvr::afw::InputLayout layout;
        Require(!fmvr::afw::ValidateGuides(guides, &layout) &&
                layout.motionWidth == 4 && layout.motionHeight == 3 &&
                layout.motionScaleX == 3 && layout.motionScaleY == -4, "low-res scale wrong");
        guides.initFlags |= 1;
        Require(!fmvr::afw::ValidateGuides(guides, &layout) && layout.motionWidth == 8 &&
                layout.motionHeight == 6 && layout.motionScaleX == 1.5f &&
                layout.motionScaleY == -2, "high-res scale wrong");
        guides.initFlags = 2;
        const auto reject = [&](auto mutate) {
            auto bad = guides;
            mutate(bad);
            Require(fmvr::afw::ValidateGuides(bad, &layout) != nullptr,
                    "invalid guides accepted");
        };
        reject([](auto& g) { g.initFlags = 0; });
        reject([](auto& g) { g.initFlags |= 0x10; });
        reject([](auto& g) { g.initFlags |= 0x80; });
        reject([](auto& g) { g.depthX = UINT_MAX; });
        reject([](auto& g) { g.motionY = 9; });
        reject([](auto& g) { g.motionScaleX = NAN; });
        reject([](auto& g) { g.motionScaleY = 0; });
        reject([](auto& g) { g.motion = g.color; });
        reject([](auto& g) { g.depth = g.motion; });
        reject([](auto& g) { g.size = 1; });
        Require(fmvr::afw::ValidateGuides(guides, nullptr), "null layout accepted");

        Inputs inputs;
        AfwPlugin plugin;
        Require(AfwPlugin::Available(), "app-local optional plugin detection failed");
        Require(plugin.EnsureLoaded(gpu.device.Get(), gpu.queue.Get()), "test plugin not loaded");
        const HMODULE module = GetModuleHandleW(L"PDAFWPlugin.dll");
        const auto getFrame = reinterpret_cast<AfwTestGetFrame>(
            GetProcAddress(module, "AfwTestGetLastFrame"));
        Require(getFrame != nullptr, "not the isolated copy-only test plugin");
        const float base[] = {0, 0, -1, 0, 0, 1, 0, 0, 1, 0, 0, 0, 200, 4, 100, 1};
        const float origin[] = {180, 0, 80};
        for (uint64_t serial = 1; serial <= 8; ++serial) {
            const int eye = static_cast<int>(serial % 2);
            guides.initFlags = serial >= 5 ? 3 : 2;
            gpu.Begin();
            Require(inputs.Capture(guides, serial, eye), "capture failed");
            Inputs::Frame captured;
            Require(!inputs.Get(serial, gpu.queue.Get(), &captured), "unsubmitted capture accepted");
            gpu.Execute(&inputs);
            Require(!inputs.Get(serial + 1, gpu.queue.Get(), &captured), "stale capture accepted");
            Require(inputs.Get(serial, gpu.queue.Get(), &captured), "matching capture missing");
            Require(!captured.metadata.commandList && !captured.metadata.depth &&
                    !captured.metadata.motion && !captured.metadata.color,
                    "borrowed resource escaped snapshot");
            const auto pixels = gpu.Read(captured.motion.Get(), D3D12_RESOURCE_STATE_COPY_DEST);
            const UINT width = captured.layout.motionWidth;
            for (UINT y = 0; y < captured.layout.motionHeight; ++y)
                for (UINT x = 0; x < width; ++x)
                    Require(pixels[y * width + x] == (0xff000000u |
                        ((y + guides.motionY) * 100 + x + guides.motionX)), "motion crop wrong");
            Require(plugin.Prepare(gpu.device.Get(), 8, 6, DXGI_FORMAT_R8G8B8A8_UNORM, 4, 3),
                    "AFW prepare failed");
            AfwPlugin::Frame frame;
            frame.eye = eye;
            frame.depth = captured.depth.Get();
            frame.velocity = captured.motion.Get();
            frame.scene = scene.Get();
            frame.depthX = guides.depthX; frame.depthY = guides.depthY;
            frame.renderWidth = 4; frame.renderHeight = 3;
            frame.motionScaleX = captured.layout.motionScaleX;
            frame.motionScaleY = captured.layout.motionScaleY;
            frame.reset = serial == 1;
            frame.mode = fmvr::afwabi::kModeCombined;
            frame.listIndex = static_cast<int>(serial % 3);
            const XrPosef left{{0, 0.1f, 0, std::sqrt(0.99f)}, {-0.03f, 0.02f, 0.1f}};
            const XrPosef right{left.orientation, {0.03f, 0.02f, 0.1f}};
            AfwPlugin::FillCamera(&frame.camera, base, origin, 2, left, right, 1.2f, 1.1f,
                                   0.02f, 15000);
            CheckIdentity(frame.camera.srcWorldToView, frame.camera.srcViewToWorld);
            CheckIdentity(frame.camera.destWorldToView, frame.camera.destViewToWorld);
            CheckIdentity(frame.camera.srcViewToClip, frame.camera.srcClipToView);
            Require(std::fabs(frame.camera.srcViewToWorld.m[12] - 10.1f) < 1e-5f &&
                    std::fabs(frame.camera.srcViewToWorld.m[13] - 2.02f) < 1e-5f &&
                    std::fabs(frame.camera.srcViewToWorld.m[14] - 10.03f) < 1e-5f,
                    "camera world origin, axes or unit conversion wrong");
            const auto& projection = frame.camera.srcViewToClip;
            const auto depthAt = [&](float z) {
                return (projection.m[10] * z + projection.m[14]) / -z;
            };
            Require(std::fabs(depthAt(-0.01f) - 1) < 1e-6f &&
                    std::fabs(depthAt(-7500)) < 1e-6f, "reversed depth clip planes wrong");
            Require(std::fabs(frame.camera.destViewToWorld.m[14] -
                              frame.camera.srcViewToWorld.m[14]) > 0.05f,
                    "world-rotated eye separation missing");
            gpu.Begin();
            Require(plugin.RecordInputs(gpu.device.Get(), gpu.list.Get(), frame),
                    "depth normalization failed");
            gpu.Execute();
            auto* result = plugin.Evaluate(frame);
            Require(result != nullptr, "plugin evaluation failed");
            gpu.Wait();
            const auto* packet = getFrame();
            Require(packet->calls == serial && packet->params.eye == eye &&
                    packet->params.mode == frame.mode &&
                    packet->params.motionVectorType == fmvr::afwabi::kMotionFromOtherEye &&
                    packet->params.motionScale[0] == frame.motionScaleX &&
                    packet->params.motionScale[1] == frame.motionScaleY &&
                    packet->params.clearBeforeWarping == frame.reset &&
                    packet->params.isHudlessColor, "AFW call metadata mismatch");
            const auto normalized = gpu.Read(packet->inputs.depth.texture, kSrv);
            for (UINT y = 0; y < 3; ++y)
                for (UINT x = 0; x < 4; ++x) {
                    float value = 0;
                    const auto bits = normalized[y * 4 + x];
                    std::memcpy(&value, &bits, 4);
                    const float expected = static_cast<float>((y + 1) * 12 + x + 2) / 1000;
                    Require(std::fabs(value - expected) < 1e-6f, "depth origin ignored");
                }
            gpu.Begin();
            plugin.RecordRestore(gpu.list.Get(), frame);
            gpu.Execute();
            Require(inputs.Seal(), "capture retirement failed");
            gpu.Wait();
            Require(gpu.Read(result, kSrv) ==
                    gpu.Read(scene.Get(), D3D12_RESOURCE_STATE_COPY_DEST),
                    "copy-only double did not produce other-eye image");
            Require(gpu.Read(depth.Get(), kInputState).size() == 120,
                    "source depth state not restored");
        }
        gpu.Begin();
        Require(inputs.Capture(guides, 9, 0), "duplicate test capture failed");
        Require(!inputs.Capture(guides, 9, 0), "duplicate evaluation accepted");
        gpu.Execute(&inputs);
        Inputs::Frame frame;
        Require(!inputs.Get(9, gpu.queue.Get(), &frame), "ambiguous evaluation usable");
        Require(inputs.Seal(), "ambiguous frame did not retire");
        gpu.Wait();
        inputs.Clear();
        Inputs differentQueue;
        gpu.Begin();
        Require(differentQueue.Capture(guides, 10, 1), "queue test capture failed");
        gpu.Execute(&differentQueue, gpu.other.Get());
        Require(!differentQueue.Get(10, gpu.queue.Get(), &frame), "cross-queue capture accepted");
        Require(differentQueue.Seal(), "producer queue retirement failed");
        gpu.Wait(gpu.other.Get());
        differentQueue.Clear();
        // Match GRID Legends' packed depth/stencil allocation, including both
        // planes, without attempting an illegal partial depth-stencil copy.
        auto packed = gpu.Texture(12, 10, DXGI_FORMAT_R32G8X24_TYPELESS,
                                   D3D12_RESOURCE_STATE_DEPTH_WRITE, true);
        D3D12_DESCRIPTOR_HEAP_DESC heapDesc{};
        heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
        heapDesc.NumDescriptors = 1;
        ComPtr<ID3D12DescriptorHeap> dsvHeap;
        Check(gpu.device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&dsvHeap)));
        D3D12_DEPTH_STENCIL_VIEW_DESC dsv{};
        dsv.Format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
        dsv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
        const auto handle = dsvHeap->GetCPUDescriptorHandleForHeapStart();
        gpu.device->CreateDepthStencilView(packed.Get(), &dsv, handle);
        gpu.Begin();
        gpu.list->ClearDepthStencilView(handle,
            D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 0.375f, 7, 0, nullptr);
        Transition(gpu.list.Get(), packed.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, kInputState);
        gpu.Execute();
        guides.depth = packed.Get();
        gpu.Begin();
        Require(inputs.Capture(guides, 11, 0), "packed depth capture failed");
        gpu.Execute(&inputs);
        Require(inputs.Get(11, gpu.queue.Get(), &frame), "packed capture unavailable");
        AfwPlugin::Frame packedFrame;
        packedFrame.eye = 0;
        packedFrame.scene = scene.Get();
        packedFrame.depth = frame.depth.Get();
        packedFrame.velocity = frame.motion.Get();
        packedFrame.depthX = guides.depthX;
        packedFrame.depthY = guides.depthY;
        gpu.Begin();
        Require(plugin.RecordInputs(gpu.device.Get(), gpu.list.Get(), packedFrame),
                "packed depth normalization failed");
        gpu.Execute();
        Require(plugin.Evaluate(packedFrame), "packed frame evaluation failed");
        gpu.Wait();
        const auto normalized = gpu.Read(getFrame()->inputs.depth.texture, kSrv);
        for (const auto bits : normalized) {
            float value = 0;
            std::memcpy(&value, &bits, 4);
            Require(value == 0.375f, "packed depth plane was corrupted");
        }
        gpu.Begin();
        plugin.RecordRestore(gpu.list.Get(), packedFrame);
        gpu.Execute();
        Require(inputs.Seal(), "packed depth retirement failed");
        gpu.Wait();
        inputs.Clear();

        // Hold the queue behind a CPU-signallable fence so reuse must fail
        // even on WARP, where an ordinary tiny copy could finish immediately.
        Inputs busy;
        ComPtr<ID3D12Fence> gate;
        Check(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate)));
        gpu.Begin();
        Require(busy.Capture(guides, 12, 0), "busy test capture failed");
        Check(gpu.list->Close());
        Check(gpu.queue->Wait(gate.Get(), 1));
        ID3D12CommandList* submitted[] = {gpu.list.Get()};
        gpu.queue->ExecuteCommandLists(1, submitted);
        busy.Submitted(gpu.queue.Get(), 1, submitted);
        Require(busy.Seal(), "busy capture seal failed");
        const bool reused = busy.Capture(guides, 13, 0);
        Check(gate->Signal(1));
        gpu.Wait();
        Require(!reused, "GPU-in-flight input slot was reused");
        busy.Clear();
        gpu.NoErrors();
        std::puts("AFW WARP capture, crops, matrices, queue pairing and copy-only host tests passed");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "AFW tests: %s\n", error.what());
        return 1;
    }
}
