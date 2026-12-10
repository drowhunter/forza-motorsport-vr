#include "../../tools/xrsim/xrsim.cpp"
#include <dxgi1_4.h>
#include <stdexcept>

using Microsoft::WRL::ComPtr;
void Check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
void CheckPixels(const Image& image) {
    Check(image.w == 16 && image.h == 16, "readback dimensions");
    const float expected[] = {0.25f, 0.5f, 0.75f, 0.5f};
    for (size_t i = 0; i < image.rgba.size(); ++i)
        Check(std::abs(image.rgba[i] - expected[i % 4]) < 0.01f, "readback RGBA/alpha mismatch");
}
int main() {
    try {
        ComPtr<IDXGIFactory4> factory;
        ComPtr<IDXGIAdapter> adapter;
        Check(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))), "factory");
        Check(SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter))), "WARP");
        ComPtr<ID3D12Device> device;
        Check(SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0,
                                        IID_PPV_ARGS(&device))), "D3D12 device");
        ComPtr<ID3D12CommandQueue> queue;
        D3D12_COMMAND_QUEUE_DESC queueDesc{};
        Check(SUCCEEDED(device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&queue))), "queue");
        XrGraphicsBindingD3D12KHR binding{XR_TYPE_GRAPHICS_BINDING_D3D12_KHR};
        binding.device = device.Get();
        binding.queue = queue.Get();
        XrSessionCreateInfo sessionInfo{XR_TYPE_SESSION_CREATE_INFO};
        sessionInfo.next = &binding;
        XrSession session{};
        Check(CreateSession({}, &sessionInfo, &session) == XR_SUCCESS, "D3D12 session");
        const float color[] = {0.25f, 0.5f, 0.75f, 0.5f};
        for (auto format : {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM}) {
            XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
            info.width = info.height = 64;
            info.arraySize = info.mipCount = info.sampleCount = 1;
            info.format = format;
            XrSwapchain chain{};
            Check(CreateSwapchain(session, &info, &chain) == XR_SUCCESS, "D3D12 swapchain");
            uint32_t count = 0;
            XrSwapchainImageD3D12KHR images[3]{};
            Check(EnumerateSwapchainImages(chain, 3, &count,
                reinterpret_cast<XrSwapchainImageBaseHeader*>(images)) == XR_SUCCESS && count == 3,
                "D3D12 image enumeration");
            ComPtr<ID3D12DescriptorHeap> heap;
            D3D12_DESCRIPTOR_HEAP_DESC heapDesc{};
            heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
            heapDesc.NumDescriptors = 1;
            Check(SUCCEEDED(device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&heap))), "RTV");
            const auto rtv = heap->GetCPUDescriptorHandleForHeapStart();
            for (int frame = 0; frame < 5; ++frame) {
                uint32_t index = 0;
                Check(AcquireSwapchainImage(chain, nullptr, &index) == XR_SUCCESS, "acquire");
                Check(WaitSwapchainImage(chain, nullptr) == XR_SUCCESS, "wait");
                device->CreateRenderTargetView(images[index].texture, nullptr, rtv);
                Check(SUCCEEDED(g_allocator12->Reset()), "allocator reset");
                Check(SUCCEEDED(g_list12->Reset(g_allocator12.Get(), nullptr)), "list reset");
                g_list12->ClearRenderTargetView(rtv, color, 0, nullptr);
                Check(SUCCEEDED(g_list12->Close()), "list close");
                ID3D12CommandList* lists[] = {g_list12.Get()};
                queue->ExecuteCommandLists(1, lists);
                Check(ReleaseSwapchainImage(chain, nullptr) == XR_SUCCESS, "release");
                XrSwapchainSubImage sub{};
                sub.swapchain = chain;
                CheckPixels(ChainImage(sub));
            }
            Check(DestroySwapchain(chain) == XR_SUCCESS, "D3D12 chain cleanup");
        }
        Check(DestroySession(session) == XR_SUCCESS, "D3D12 cleanup");
        ComPtr<ID3D11Device> device11;
        ComPtr<ID3D11DeviceContext> context;
        Check(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr,
            0, D3D11_SDK_VERSION, &device11, nullptr, &context)), "D3D11 device");
        XrGraphicsBindingD3D11KHR binding11{XR_TYPE_GRAPHICS_BINDING_D3D11_KHR};
        binding11.device = device11.Get();
        sessionInfo.next = &binding11;
        Check(CreateSession({}, &sessionInfo, &session) == XR_SUCCESS, "D3D11 session");
        XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        info.width = info.height = 64;
        info.arraySize = info.mipCount = info.sampleCount = 1;
        info.format = DXGI_FORMAT_R8G8B8A8_UNORM;
        XrSwapchain chain{};
        Check(CreateSwapchain(session, &info, &chain) == XR_SUCCESS, "D3D11 swapchain");
        XrSwapchainImageD3D11KHR images[3]{};
        uint32_t count = 0;
        Check(EnumerateSwapchainImages(chain, 3, &count,
            reinterpret_cast<XrSwapchainImageBaseHeader*>(images)) == XR_SUCCESS, "D3D11 images");
        D3D11_RENDER_TARGET_VIEW_DESC desc{};
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        ComPtr<ID3D11RenderTargetView> rtv;
        Check(SUCCEEDED(device11->CreateRenderTargetView(images[0].texture, &desc, &rtv)), "D3D11 RTV");
        context->ClearRenderTargetView(rtv.Get(), color);
        uint32_t index = 0;
        Check(AcquireSwapchainImage(chain, nullptr, &index) == XR_SUCCESS && index == 0, "D3D11 acquire");
        Check(ReleaseSwapchainImage(chain, nullptr) == XR_SUCCESS, "D3D11 release");
        XrSwapchainSubImage sub{};
        sub.swapchain = chain;
        CheckPixels(ChainImage(sub));
        Check(DestroySwapchain(chain) == XR_SUCCESS, "D3D11 chain cleanup");
        Check(DestroySession(session) == XR_SUCCESS, "D3D11 cleanup");
        std::puts("xrsim D3D11/D3D12 WARP: ring, RGBA/BGRA and alpha readback passed");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
