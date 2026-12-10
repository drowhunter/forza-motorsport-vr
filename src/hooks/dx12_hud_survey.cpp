#include "hooks/dx12_hud_survey.h"

#include <windows.h>

#include <d3d12.h>
#include <dxgi1_4.h>

#include <atomic>
#include <map>
#include <mutex>
#include <vector>

#include "hooks/dx12_shader_hunter.h"
#include "common/vtable_hook.h"
#include "openxr/xr_head_tracker.h"
#include "common/util/log.h"

namespace fmvr::hooks12 {
namespace {

// ID3D12Device: ... CreateShaderResourceView(18), CreateUnorderedAccessView(19),
// CreateRenderTargetView(20).
constexpr size_t kCreateRenderTargetViewIndex = 20;
// ID3D12GraphicsCommandList: DrawInstanced(12), DrawIndexedInstanced(13), ...
// SOSetTargets(45), OMSetRenderTargets(46).
constexpr size_t kDrawInstancedIndex = 12;
constexpr size_t kDrawIndexedInstancedIndex = 13;
constexpr size_t kOMSetRenderTargetsIndex = 46;

using PFN_CreateRenderTargetView = void(STDMETHODCALLTYPE*)(ID3D12Device*, ID3D12Resource*,
                                                            const D3D12_RENDER_TARGET_VIEW_DESC*,
                                                            D3D12_CPU_DESCRIPTOR_HANDLE);
using PFN_OMSetRenderTargets = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT,
                                                        const D3D12_CPU_DESCRIPTOR_HANDLE*, BOOL,
                                                        const D3D12_CPU_DESCRIPTOR_HANDLE*);
using PFN_DrawInstanced = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, UINT, UINT,
                                                   UINT);
using PFN_DrawIndexedInstanced = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, UINT,
                                                          UINT, INT, UINT);

VTableHook g_createRtvHook;
VTableHook g_setTargetsHook;
VTableHook g_drawHook;
VTableHook g_drawIndexedHook;

// 0 idle; 3, 2 warming up (so every list's current target is known); 1
// recording; the Present that ends the recording frame writes the report.
std::atomic<int> g_phase{0};

std::mutex g_mutex;
// Descriptor handle -> what it is a view of. Maintained always: views are
// created long before anyone asks for a survey.
struct ViewInfo {
    ID3D12Resource* resource = nullptr;
    UINT width = 0;
    UINT height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
};
std::map<SIZE_T, ViewInfo> g_views;
std::vector<ID3D12Resource*> g_backbuffers;

// One run of draws to one target on one command list.
struct Pass {
    ID3D12GraphicsCommandList* list = nullptr;
    ViewInfo target;
    UINT targetCount = 0;
    bool hasDepth = false;
    bool backbuffer = false;
    UINT draws = 0;
    UINT64 elements = 0;
    std::vector<UINT> firstDraws;  // element count of the first few draws
};
std::vector<Pass> g_passes;
std::map<ID3D12GraphicsCommandList*, size_t> g_currentPass;

// HUD split state. The scene texture is created at Present and used from
// whichever game thread records the HUD list; g_mutex guards it.
ID3D12Resource* g_sceneTexture = nullptr;
D3D12_RESOURCE_DESC g_sceneDesc{};
using PFN_ClearRenderTargetView = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,
                                                           D3D12_CPU_DESCRIPTOR_HANDLE,
                                                           const FLOAT[4], UINT, const D3D12_RECT*);
std::atomic<bool> g_splitWanted{false};
bool g_splitDoneThisFrame = false;  // the frame being recorded
bool g_splitFramePending = false;   // handed to Present
int g_uiBindsThisFrame = 0;         // UI-pass binds of the backbuffer, frame being recorded
bool g_fullScreenUiPending = false;

bool IsBackbuffer(ID3D12Resource* resource) {
    for (ID3D12Resource* backbuffer : g_backbuffers) {
        if (backbuffer == resource) {
            return true;
        }
    }
    return false;
}

void STDMETHODCALLTYPE CreateRenderTargetViewDetour(ID3D12Device* device, ID3D12Resource* resource,
                                                    const D3D12_RENDER_TARGET_VIEW_DESC* desc,
                                                    D3D12_CPU_DESCRIPTOR_HANDLE destination) {
    g_createRtvHook.Original<PFN_CreateRenderTargetView>()(device, resource, desc, destination);
    ViewInfo info;
    info.resource = resource;
    if (resource != nullptr) {
        const D3D12_RESOURCE_DESC resourceDesc = resource->GetDesc();
        info.width = static_cast<UINT>(resourceDesc.Width);
        info.height = resourceDesc.Height;
        info.format = desc != nullptr ? desc->Format : resourceDesc.Format;
    }
    std::lock_guard<std::mutex> lock(g_mutex);
    g_views[destination.ptr] = info;
}

void STDMETHODCALLTYPE OMSetRenderTargetsDetour(ID3D12GraphicsCommandList* list, UINT count,
                                                const D3D12_CPU_DESCRIPTOR_HANDLE* targets,
                                                BOOL singleRange,
                                                const D3D12_CPU_DESCRIPTOR_HANDLE* depth) {
    // The HUD pass: one colour target, with depth, and the target is the
    // backbuffer. (The scene's final blit binds it without depth.)
    if (count == 1 && depth != nullptr && targets != nullptr &&
        g_splitWanted.load(std::memory_order_relaxed)) {
        std::lock_guard<std::mutex> lock(g_mutex);
        const auto found = g_views.find(targets[0].ptr);
        if (found != g_views.end() && IsBackbuffer(found->second.resource)) {
            ++g_uiBindsThisFrame;
        }
        if (!g_splitDoneThisFrame && g_sceneTexture != nullptr && found != g_views.end() &&
            IsBackbuffer(found->second.resource)) {
            ID3D12Resource* backbuffer = found->second.resource;
            const D3D12_RESOURCE_DESC desc = backbuffer->GetDesc();
            if (desc.Width == g_sceneDesc.Width && desc.Height == g_sceneDesc.Height &&
                desc.Format == g_sceneDesc.Format) {
                D3D12_RESOURCE_BARRIER barrier{};
                barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                barrier.Transition.pResource = backbuffer;
                barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
                barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
                list->ResourceBarrier(1, &barrier);
                list->CopyResource(g_sceneTexture, backbuffer);
                barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
                barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
                list->ResourceBarrier(1, &barrier);
                const FLOAT transparent[4] = {0.0f, 0.0f, 0.0f, 0.0f};
                // ClearRenderTargetView is vtable slot 48; called through the
                // interface as usual.
                list->ClearRenderTargetView(targets[0], transparent, 0, nullptr);
                g_splitDoneThisFrame = true;
            }
        }
    }

    g_setTargetsHook.Original<PFN_OMSetRenderTargets>()(list, count, targets, singleRange, depth);
    if (ShaderHunterCapturing()) {
        bool scene = false;
        if (count >= 1 && depth != nullptr && targets != nullptr) {
            std::lock_guard<std::mutex> lock(g_mutex);
            const auto found = g_views.find(targets[0].ptr);
            scene = found != g_views.end() && !IsBackbuffer(found->second.resource);
        }
        ShaderHunterNoteTarget(scene);
    }
    if (g_phase.load(std::memory_order_relaxed) == 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_mutex);
    Pass pass;
    pass.list = list;
    pass.targetCount = count;
    pass.hasDepth = depth != nullptr;
    if (count > 0 && targets != nullptr) {
        const auto found = g_views.find(targets[0].ptr);
        if (found != g_views.end()) {
            pass.target = found->second;
            pass.backbuffer = IsBackbuffer(found->second.resource);
        }
    }
    g_currentPass[list] = g_passes.size();
    g_passes.push_back(pass);
}

void RecordDraw(ID3D12GraphicsCommandList* list, UINT elements, UINT instances) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const auto found = g_currentPass.find(list);
    if (found == g_currentPass.end()) {
        return;
    }
    Pass& pass = g_passes[found->second];
    ++pass.draws;
    pass.elements += static_cast<UINT64>(elements) * instances;
    if (pass.firstDraws.size() < 12) {
        pass.firstDraws.push_back(elements);
    }
}

void STDMETHODCALLTYPE DrawInstancedDetour(ID3D12GraphicsCommandList* list, UINT vertices,
                                           UINT instances, UINT startVertex, UINT startInstance) {
    if (ShaderHunterOnDraw(list, vertices)) {
        return;
    }
    if (g_phase.load(std::memory_order_relaxed) == 1) {
        RecordDraw(list, vertices, instances);
    }
    g_drawHook.Original<PFN_DrawInstanced>()(list, vertices, instances, startVertex, startInstance);
}

void STDMETHODCALLTYPE DrawIndexedInstancedDetour(ID3D12GraphicsCommandList* list, UINT indices,
                                                  UINT instances, UINT startIndex, INT baseVertex,
                                                  UINT startInstance) {
    if (ShaderHunterOnDraw(list, indices)) {
        return;
    }
    if (g_phase.load(std::memory_order_relaxed) == 1) {
        RecordDraw(list, indices, instances);
    }
    g_drawIndexedHook.Original<PFN_DrawIndexedInstanced>()(list, indices, instances, startIndex,
                                                           baseVertex, startInstance);
}

void WriteReport() {
    GVR_INFO("hud survey: %zu target bindings this frame (in recording order, per list)",
             g_passes.size());
    for (size_t i = 0; i < g_passes.size(); ++i) {
        const Pass& pass = g_passes[i];
        if (pass.draws == 0) {
            continue;
        }
        char first[160] = {};
        size_t used = 0;
        for (const UINT elements : pass.firstDraws) {
            used += std::snprintf(first + used, sizeof(first) - used, " %u", elements);
            if (used >= sizeof(first) - 12) {
                break;
            }
        }
        GVR_INFO("hud survey: #%03zu list %p -> %s%p %ux%u fmt %d x%u%s  %u draws, %llu elements; "
                 "first:%s",
                 i, pass.list, pass.backbuffer ? "BACKBUFFER " : "", pass.target.resource,
                 pass.target.width, pass.target.height, static_cast<int>(pass.target.format),
                 pass.targetCount, pass.hasDepth ? " +depth" : "", pass.draws,
                 static_cast<unsigned long long>(pass.elements), first);
    }
    GVR_INFO("hud survey: end");
}

}  // namespace

bool InstallHudSurveyHooks(ID3D12Device* device) {
    ID3D12CommandAllocator* allocator = nullptr;
    ID3D12GraphicsCommandList* list = nullptr;
    bool ok = false;
    if (SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                 IID_PPV_ARGS(&allocator))) &&
        SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                            IID_PPV_ARGS(&list)))) {
        ok = g_setTargetsHook.Install(list, kOMSetRenderTargetsIndex,
                                      reinterpret_cast<void*>(&OMSetRenderTargetsDetour)) &&
             g_drawHook.Install(list, kDrawInstancedIndex,
                                reinterpret_cast<void*>(&DrawInstancedDetour)) &&
             g_drawIndexedHook.Install(list, kDrawIndexedInstancedIndex,
                                       reinterpret_cast<void*>(&DrawIndexedInstancedDetour)) &&
             g_createRtvHook.Install(device, kCreateRenderTargetViewIndex,
                                     reinterpret_cast<void*>(&CreateRenderTargetViewDetour));
    }
    if (list != nullptr) list->Release();
    if (allocator != nullptr) allocator->Release();
    return ok;
}

void RequestHudSurvey() {
    int expected = 0;
    if (g_phase.compare_exchange_strong(expected, 3)) {
        GVR_INFO("hud survey: requested");
    }
}

void* TakeSplitSceneTexture(bool* fullScreenUi) {
    std::lock_guard<std::mutex> lock(g_mutex);
    *fullScreenUi = g_fullScreenUiPending;
    const bool pending = g_splitFramePending;
    g_splitFramePending = false;
    return pending ? g_sceneTexture : nullptr;
}

namespace {

// Frame boundary for the split: note whether the frame just finished was
// split, keep the backbuffer list current, and make sure the scene texture
// matches the backbuffer.
void SplitOnPresent(IDXGISwapChain* swapChain) {
    const bool wanted = xr12::WantHudSplit();
    std::lock_guard<std::mutex> lock(g_mutex);
    g_splitFramePending = g_splitDoneThisFrame;
    g_splitDoneThisFrame = false;
    g_fullScreenUiPending = g_uiBindsThisFrame >= 2;
    g_uiBindsThisFrame = 0;

    g_backbuffers.clear();
    IDXGISwapChain3* swapChain3 = nullptr;
    DXGI_SWAP_CHAIN_DESC desc{};
    if (FAILED(swapChain->GetDesc(&desc)) ||
        FAILED(swapChain->QueryInterface(IID_PPV_ARGS(&swapChain3)))) {
        g_splitWanted.store(false);
        return;
    }
    ID3D12Resource* first = nullptr;
    for (UINT i = 0; i < desc.BufferCount; ++i) {
        ID3D12Resource* buffer = nullptr;
        if (SUCCEEDED(swapChain3->GetBuffer(i, IID_PPV_ARGS(&buffer)))) {
            g_backbuffers.push_back(buffer);
            if (first == nullptr) {
                first = buffer;
                first->AddRef();
            }
            buffer->Release();  // compared by address only
        }
    }
    swapChain3->Release();

    if (wanted && first != nullptr) {
        const D3D12_RESOURCE_DESC want = first->GetDesc();
        if (g_sceneTexture == nullptr || want.Width != g_sceneDesc.Width ||
            want.Height != g_sceneDesc.Height || want.Format != g_sceneDesc.Format) {
            // The old texture may still be referenced by a frame in flight;
            // it is leaked rather than released under the GPU (resizes are rare).
            g_sceneTexture = nullptr;
            ID3D12Device* device = nullptr;
            if (SUCCEEDED(first->GetDevice(IID_PPV_ARGS(&device)))) {
                D3D12_HEAP_PROPERTIES heap{};
                heap.Type = D3D12_HEAP_TYPE_DEFAULT;
                D3D12_RESOURCE_DESC sceneDesc = want;
                sceneDesc.Flags = D3D12_RESOURCE_FLAG_NONE;
                if (SUCCEEDED(device->CreateCommittedResource(
                        &heap, D3D12_HEAP_FLAG_NONE, &sceneDesc, D3D12_RESOURCE_STATE_COPY_DEST,
                        nullptr, IID_PPV_ARGS(&g_sceneTexture)))) {
                    g_sceneDesc = want;
                    GVR_INFO("hud split: scene texture %llux%u",
                             static_cast<unsigned long long>(want.Width), want.Height);
                }
                device->Release();
            }
        }
    }
    if (first != nullptr) {
        first->Release();
    }
    g_splitWanted.store(wanted && g_sceneTexture != nullptr);
}

}  // namespace

void HudSurveyOnPresent(IDXGISwapChain* swapChain) {
    SplitOnPresent(swapChain);
    const int phase = g_phase.load(std::memory_order_relaxed);
    if (phase == 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_mutex);
    if (phase == 1) {
        WriteReport();
        g_passes.clear();
        g_currentPass.clear();
    } else {
        // A list's target can stay bound across a frame boundary: carry each
        // list's current target into the next frame as a pass with no draws.
        std::vector<Pass> carried;
        for (auto& entry : g_currentPass) {
            Pass pass = g_passes[entry.second];
            pass.draws = 0;
            pass.elements = 0;
            pass.firstDraws.clear();
            entry.second = carried.size();
            carried.push_back(pass);
        }
        g_passes.swap(carried);
    }

    g_phase.store(phase - 1, std::memory_order_relaxed);
}

}  // namespace fmvr::hooks12
