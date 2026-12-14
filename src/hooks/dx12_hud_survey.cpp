#include "hooks/dx12_hud_survey.h"

#include <windows.h>

#include <d3d12.h>
#include <dxgi1_4.h>

#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <vector>

#include "hooks/dx12_shader_hunter.h"
#include "common/vtable_hook.h"
#include "openxr/xr_head_tracker.h"
#include "common/util/log.h"
#include "vr12_settings.h"
#include <cstdio>

namespace fmvr::hooks12 {
namespace {

// ID3D12Device: ... CreateShaderResourceView(18), CreateUnorderedAccessView(19),
// CreateRenderTargetView(20).
constexpr size_t kCreateRenderTargetViewIndex = 20;
// ID3D12Device::CopyDescriptors(23), CopyDescriptorsSimple(24).
constexpr size_t kCopyDescriptorsIndex = 23;
constexpr size_t kCopyDescriptorsSimpleIndex = 24;
// ID3D12GraphicsCommandList: DrawInstanced(12), DrawIndexedInstanced(13), ...
// SOSetTargets(45), OMSetRenderTargets(46).
constexpr size_t kDrawInstancedIndex = 12;
constexpr size_t kDrawIndexedInstancedIndex = 13;
constexpr size_t kOMSetRenderTargetsIndex = 46;
// ID3D12GraphicsCommandList::ResourceBarrier.
constexpr size_t kResourceBarrierIndex = 26;
// ID3D12GraphicsCommandList7::Barrier (enhanced barriers).
constexpr size_t kBarrierIndex = 80;
// ExecuteIndirect(59); ID3D12GraphicsCommandList4::BeginRenderPass(68);
// ID3D12GraphicsCommandList6::DispatchMesh(79).
constexpr size_t kExecuteIndirectIndex = 59;
constexpr size_t kDispatchIndex = 14;
constexpr size_t kExecuteBundleIndex = 27;
using PFN_ExecuteBundle = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,
                                                   ID3D12GraphicsCommandList*);
using PFN_Dispatch = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, UINT, UINT);
// CopyTextureRegion(16), CopyResource(17).
constexpr size_t kCopyTextureRegionIndex = 16;
constexpr size_t kCopyResourceIndex = 17;
using PFN_CopyTextureRegion = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,
                                                       const D3D12_TEXTURE_COPY_LOCATION*, UINT,
                                                       UINT, UINT,
                                                       const D3D12_TEXTURE_COPY_LOCATION*,
                                                       const D3D12_BOX*);
using PFN_CopyResource = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12Resource*,
                                                  ID3D12Resource*);
constexpr size_t kBeginRenderPassIndex = 68;
constexpr size_t kDispatchMeshIndex = 79;
using PFN_BeginRenderPass = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList4*, UINT,
                                                     const D3D12_RENDER_PASS_RENDER_TARGET_DESC*,
                                                     const D3D12_RENDER_PASS_DEPTH_STENCIL_DESC*,
                                                     D3D12_RENDER_PASS_FLAGS);
using PFN_ExecuteIndirect = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,
                                                     ID3D12CommandSignature*, UINT,
                                                     ID3D12Resource*, UINT64, ID3D12Resource*,
                                                     UINT64);
using PFN_DispatchMesh = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList6*, UINT, UINT, UINT);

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
VTableHook g_copyDescriptorsHook;
VTableHook g_copyDescriptorsSimpleHook;
using PFN_CopyDescriptors = void(STDMETHODCALLTYPE*)(ID3D12Device*, UINT,
                                                     const D3D12_CPU_DESCRIPTOR_HANDLE*,
                                                     const UINT*, UINT,
                                                     const D3D12_CPU_DESCRIPTOR_HANDLE*,
                                                     const UINT*, D3D12_DESCRIPTOR_HEAP_TYPE);
using PFN_CopyDescriptorsSimple = void(STDMETHODCALLTYPE*)(ID3D12Device*, UINT,
                                                           D3D12_CPU_DESCRIPTOR_HANDLE,
                                                           D3D12_CPU_DESCRIPTOR_HANDLE,
                                                           D3D12_DESCRIPTOR_HEAP_TYPE);
UINT g_rtvIncrement = 0;
VTableHook g_setTargetsHook;
VTableHook g_drawHook;
VTableHook g_beginRenderPassHook;
VTableHook g_dispatchHook;
VTableHook g_executeBundleHook;
VTableHook g_copyTextureRegionHook;
VTableHook g_copyResourceHook;
VTableHook g_executeIndirectHook;
VTableHook g_dispatchMeshHook;
VTableHook g_drawIndexedHook;
VTableHook g_barrierHook;
// ID3D12GraphicsCommandList::Reset: a new recording.
constexpr size_t kResetIndex = 10;
using PFN_Reset = HRESULT(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12CommandAllocator*,
                                              ID3D12PipelineState*);
VTableHook g_resetHook;
VTableHook g_enhancedBarrierHook;
using PFN_Barrier = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT32,
                                             const D3D12_BARRIER_GROUP*);
using PFN_ResourceBarrier = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT,
                                                     const D3D12_RESOURCE_BARRIER*);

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
    bool copied = false;  // came from CopyDescriptors(Simple)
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

// Developer probe (Ctrl+F12 with dev_keys, 16 states): skip one class of
// draws to see which pass draws what. Draws to: 1 full-size RGBA16F
// targets, 2 full-size RGBA8 targets, 3 targets whose view is unknown,
// 4 half-size targets, 5 other sizes, 6 / 7 the full-size R11G11B10 scene's
// 6-element / other draws, 8 the backbuffer, 9 full-size targets of other
// formats; 10 / 11 clear the backbuffer to alpha 0 / 1 before each draw into
// it; 12 skip compute dispatches after a backbuffer bind (needs
// g_dispatchWatch); 13 copied views; 14 copied views of full-size RGBA16F
// targets (the race HUD); 15 redirect those to our texture (the HUD split).
std::atomic<int> g_hudProbe{0};
// Each list's last bound target and its probe class.
struct ProbeTarget {
    int kind = 0;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
};
std::mutex g_probeMutex;
std::map<ID3D12GraphicsCommandList*, ProbeTarget> g_probeTargets;
ProbeTarget ProbeOf(ID3D12GraphicsCommandList* list) {
    std::lock_guard<std::mutex> lock(g_probeMutex);
    const auto found = g_probeTargets.find(list);
    return found != g_probeTargets.end() ? found->second : ProbeTarget{};
}
bool ProbeSkips(ID3D12GraphicsCommandList* list, UINT elements) {
    const int probe = g_hudProbe.load(std::memory_order_relaxed);
    if (probe == 0) return false;
    const int kind = ProbeOf(list).kind;
    if (kind == 0) return false;
    if (kind == 6) {  // the scene target: 6 = its 6-element draws, 7 = the rest
        return probe == (elements == 6 ? 6 : 7);
    }
    return kind == probe;
}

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
// Full-screen UI is told by two UI-pass binds of the backbuffer in one
// command list recording (not per Present: the race HUD pass, one bind, is
// sometimes recorded twice between two Presents). Lists with one bind since
// their last Reset, and whether a list reached two this frame.
std::vector<ID3D12GraphicsCommandList*> g_uiBoundLists;
bool g_fullScreenUiThisFrame = false;
bool g_fullScreenUiPending = false;

// Forza's HUD (ENGINE-NOTES "HUD layer"): the game draws its 2D UI into its
// own full-size RGBA8 target, bound with two more targets and no depth, and
// the final blit composites it over the scene into the backbuffer. When the
// game moves that target out of RENDER_TARGET, the mod copies it into
// g_hudTexture and clears it, so the backbuffer gets the scene alone.
std::atomic<ID3D12Resource*> g_uiTarget{nullptr};
ID3D12Resource* g_hudTexture = nullptr;  // COPY_DEST between uses
D3D12_RESOURCE_DESC g_hudDesc{};
ID3D12DescriptorHeap* g_uiRtvHeap = nullptr;  // one RTV of g_uiTarget, ours
ID3D12Resource* g_uiRtvFor = nullptr;
bool g_hudDoneThisFrame = false;
bool g_hudFramePending = false;

std::atomic<bool> g_uiWatch{false};
constexpr bool kUiLayerSplit = false;
UINT64 g_backbufferWidth = 0;
UINT g_backbufferHeight = 0;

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

// Render target views copied from one heap to another (the game builds its
// race HUD's views in a staging heap and copies them, 2026-12-13): the copy
// is a view of the same resource.
void CopyViews(SIZE_T destination, SIZE_T source, UINT count) {
    std::lock_guard<std::mutex> lock(g_mutex);
    for (UINT i = 0; i < count; ++i) {
        const auto found = g_views.find(source + static_cast<SIZE_T>(i) * g_rtvIncrement);
        if (found != g_views.end()) {
            ViewInfo copy = found->second;
            copy.copied = true;
            g_views[destination + static_cast<SIZE_T>(i) * g_rtvIncrement] = copy;
        } else {
            g_views.erase(destination + static_cast<SIZE_T>(i) * g_rtvIncrement);
        }
    }
}

void STDMETHODCALLTYPE CopyDescriptorsSimpleDetour(ID3D12Device* device, UINT count,
                                                   D3D12_CPU_DESCRIPTOR_HANDLE destination,
                                                   D3D12_CPU_DESCRIPTOR_HANDLE source,
                                                   D3D12_DESCRIPTOR_HEAP_TYPE type) {
    g_copyDescriptorsSimpleHook.Original<PFN_CopyDescriptorsSimple>()(device, count, destination,
                                                                      source, type);
    if (type == D3D12_DESCRIPTOR_HEAP_TYPE_RTV && g_rtvIncrement != 0) {
        CopyViews(destination.ptr, source.ptr, count);
    }
}

void STDMETHODCALLTYPE CopyDescriptorsDetour(ID3D12Device* device, UINT destRanges,
                                             const D3D12_CPU_DESCRIPTOR_HANDLE* destStarts,
                                             const UINT* destSizes, UINT sourceRanges,
                                             const D3D12_CPU_DESCRIPTOR_HANDLE* sourceStarts,
                                             const UINT* sourceSizes,
                                             D3D12_DESCRIPTOR_HEAP_TYPE type) {
    g_copyDescriptorsHook.Original<PFN_CopyDescriptors>()(device, destRanges, destStarts,
                                                          destSizes, sourceRanges, sourceStarts,
                                                          sourceSizes, type);
    if (type != D3D12_DESCRIPTOR_HEAP_TYPE_RTV || g_rtvIncrement == 0 || destStarts == nullptr ||
        sourceStarts == nullptr) {
        return;
    }
    // Walk both range lists in step, one descriptor at a time.
    UINT d = 0, dOffset = 0, s = 0, sOffset = 0;
    while (d < destRanges && s < sourceRanges) {
        const UINT dSize = destSizes != nullptr ? destSizes[d] : 1;
        const UINT sSize = sourceSizes != nullptr ? sourceSizes[s] : 1;
        CopyViews(destStarts[d].ptr + static_cast<SIZE_T>(dOffset) * g_rtvIncrement,
                  sourceStarts[s].ptr + static_cast<SIZE_T>(sOffset) * g_rtvIncrement, 1);
        if (++dOffset >= dSize) { ++d; dOffset = 0; }
        if (++sOffset >= sSize) { ++s; sOffset = 0; }
    }
}

// Probe class of a render target view (see g_hudProbe).
int ProbeKind(SIZE_T rtv) {
    if (rtv == 0) return 0;
    std::lock_guard<std::mutex> lock(g_mutex);
    const auto found = g_views.find(rtv);
    if (found == g_views.end()) return 3;
    if (found->second.copied && g_hudProbe.load(std::memory_order_relaxed) == 13) return 13;
    if (found->second.copied && g_hudProbe.load(std::memory_order_relaxed) == 14 &&
        found->second.width == g_backbufferWidth &&
        found->second.format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
        return 14;
    }
    if (IsBackbuffer(found->second.resource)) return 8;
    const ViewInfo& v = found->second;
    const bool full = v.width == g_backbufferWidth && v.height == g_backbufferHeight;
    if (full && v.format == DXGI_FORMAT_R16G16B16A16_FLOAT) return 1;
    if (full && v.format == DXGI_FORMAT_R8G8B8A8_UNORM) return 2;
    if (v.width * 2 == g_backbufferWidth) return 4;
    if (!full) return 5;
    if (v.format == DXGI_FORMAT_R11G11B10_FLOAT) return 6;
    return 9;
}

void NoteProbeTargets(ID3D12GraphicsCommandList* list, SIZE_T rtv) {
    if (g_hudProbe.load(std::memory_order_relaxed) == 0 &&
        g_phase.load(std::memory_order_relaxed) != 1) {
        return;
    }
    ProbeTarget target;
    target.kind = ProbeKind(rtv);
    target.rtv.ptr = rtv;
    std::lock_guard<std::mutex> lock(g_probeMutex);
    g_probeTargets[list] = target;
}

// Probes 10 / 11: clear the backbuffer to alpha 0 / 1 just before each draw
// into it (in race, the game's final full-screen draw).
void ProbeClearBeforeBlit(ID3D12GraphicsCommandList* list) {
    const int probe = g_hudProbe.load(std::memory_order_relaxed);
    if (probe != 10 && probe != 11) return;
    const ProbeTarget target = ProbeOf(list);
    if (target.kind == 8) {
        static std::atomic<unsigned> logged{0};
        if (log::CountCall(logged) < 3) {
            GVR_INFO("hud probe: clearing the backbuffer before a draw");
        }
        const FLOAT colour[4] = {0.0f, 0.0f, 0.0f, probe == 11 ? 1.0f : 0.0f};
        list->ClearRenderTargetView(target.rtv, colour, 0, nullptr);
    }
}

// Draw paths besides DrawInstanced / DrawIndexedInstanced: render passes,
// indirect draws, mesh shaders. Counted per survey frame.
std::atomic<int> g_renderPasses{0};
std::atomic<int> g_indirect{0};
std::atomic<int> g_mesh{0};

void STDMETHODCALLTYPE BeginRenderPassDetour(ID3D12GraphicsCommandList4* list, UINT count,
                                             const D3D12_RENDER_PASS_RENDER_TARGET_DESC* targets,
                                             const D3D12_RENDER_PASS_DEPTH_STENCIL_DESC* depth,
                                             D3D12_RENDER_PASS_FLAGS flags) {
    const SIZE_T rtv = count >= 1 && targets != nullptr ? targets[0].cpuDescriptor.ptr : 0;
    if (g_phase.load(std::memory_order_relaxed) == 1 && g_renderPasses.fetch_add(1) < 40) {
        const int kind = ProbeKind(rtv);
        GVR_INFO("hud survey: BeginRenderPass list %p, %u targets, kind %d%s", list, count, kind,
                 depth != nullptr ? " +depth" : "");
    }
    g_beginRenderPassHook.Original<PFN_BeginRenderPass>()(list, count, targets, depth, flags);
    NoteProbeTargets(list, rtv);
}

void STDMETHODCALLTYPE ExecuteIndirectDetour(ID3D12GraphicsCommandList* list,
                                             ID3D12CommandSignature* signature, UINT maxCount,
                                             ID3D12Resource* args, UINT64 argsOffset,
                                             ID3D12Resource* countBuffer, UINT64 countOffset) {
    if (g_phase.load(std::memory_order_relaxed) == 1 && g_indirect.fetch_add(1) < 40) {
        GVR_INFO("hud survey: ExecuteIndirect list %p, max %u, probe-list kind %d", list,
                 maxCount, ProbeOf(list).kind);
    }
    if (ProbeSkips(list, 0)) return;
    g_executeIndirectHook.Original<PFN_ExecuteIndirect>()(list, signature, maxCount, args,
                                                          argsOffset, countBuffer, countOffset);
}

// Compute dispatches on a list whose last bound target is the backbuffer
// (probe 12 skips them).
std::atomic<int> g_backbufferDispatches{0};
constexpr bool g_dispatchWatch = false;  // 2026-12-13: none in a race
void STDMETHODCALLTYPE DispatchDetour(ID3D12GraphicsCommandList* list, UINT x, UINT y, UINT z) {
    if (g_dispatchWatch && ProbeOf(list).kind == 8) {
        if (g_phase.load(std::memory_order_relaxed) == 1 &&
            g_backbufferDispatches.fetch_add(1) < 20) {
            GVR_INFO("hud survey: Dispatch %ux%ux%u on list %p after a backbuffer bind", x, y, z,
                     list);
        }
        if (g_hudProbe.load(std::memory_order_relaxed) == 12) return;
    }
    g_dispatchHook.Original<PFN_Dispatch>()(list, x, y, z);
}

std::atomic<int> g_bundles{0};
void STDMETHODCALLTYPE ExecuteBundleDetour(ID3D12GraphicsCommandList* list,
                                           ID3D12GraphicsCommandList* bundle) {
    const int kind = ProbeOf(list).kind;
    if (g_phase.load(std::memory_order_relaxed) == 1 && g_bundles.fetch_add(1) < 40) {
        GVR_INFO("hud survey: ExecuteBundle %p on list %p, target kind %d", bundle, list, kind);
    }
    const int probe = g_hudProbe.load(std::memory_order_relaxed);
    if (probe != 0 && (kind == probe || (kind == 6 && probe == 7))) return;
    g_executeBundleHook.Original<PFN_ExecuteBundle>()(list, bundle);
}

void STDMETHODCALLTYPE DispatchMeshDetour(ID3D12GraphicsCommandList6* list, UINT x, UINT y,
                                          UINT z) {
    if (g_phase.load(std::memory_order_relaxed) == 1 && g_mesh.fetch_add(1) < 40) {
        GVR_INFO("hud survey: DispatchMesh list %p, %ux%ux%u", list, x, y, z);
    }
    if (ProbeSkips(reinterpret_cast<ID3D12GraphicsCommandList*>(list), 0)) return;
    g_dispatchMeshHook.Original<PFN_DispatchMesh>()(list, x, y, z);
}

void LogCopyToBackbuffer(const char* what, ID3D12GraphicsCommandList* list,
                         ID3D12Resource* destination, ID3D12Resource* source) {
    if (g_phase.load(std::memory_order_relaxed) != 1) return;
    bool backbuffer = false;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        backbuffer = IsBackbuffer(destination);
    }
    if (!backbuffer || source == nullptr) return;
    const D3D12_RESOURCE_DESC desc = source->GetDesc();
    GVR_INFO("hud survey: %s into the BACKBUFFER on list %p from %p %llux%u fmt %d", what, list,
             source, static_cast<unsigned long long>(desc.Width), desc.Height,
             static_cast<int>(desc.Format));
}

void STDMETHODCALLTYPE CopyTextureRegionDetour(ID3D12GraphicsCommandList* list,
                                               const D3D12_TEXTURE_COPY_LOCATION* destination,
                                               UINT x, UINT y, UINT z,
                                               const D3D12_TEXTURE_COPY_LOCATION* source,
                                               const D3D12_BOX* box) {
    if (destination != nullptr && source != nullptr) {
        LogCopyToBackbuffer("CopyTextureRegion", list, destination->pResource, source->pResource);
    }
    g_copyTextureRegionHook.Original<PFN_CopyTextureRegion>()(list, destination, x, y, z, source,
                                                              box);
}

void STDMETHODCALLTYPE CopyResourceDetour(ID3D12GraphicsCommandList* list,
                                          ID3D12Resource* destination, ID3D12Resource* source) {
    LogCopyToBackbuffer("CopyResource", list, destination, source);
    g_copyResourceHook.Original<PFN_CopyResource>()(list, destination, source);
}

// The race HUD split (ENGINE-NOTES "Race HUD"): the game draws its race HUD
// into the full-size RGBA16F target that also holds the scene, through
// render target views it copied from a staging heap; the scene composite
// uses the view it created. Binds of those copied views go to a texture of
// ours instead, which becomes the HUD panel. Active while the headset wants a
// HUD split, or under probe 15.
//
// The texture is cleared at the first redirected bind of each command list
// recording (a list's Reset starts a new one), not once per Present: Forza
// records its HUD out of step with Present (between two Presents it records
// the HUD pass twice about a third of the time, and almost nothing in
// others), so a per-Present clear sometimes let one frame's HUD be drawn over
// the previous one, which brightens every translucent backing
// (headset run 9: the speedometer dial "dimming"). Clearing in the game's own
// list also keeps the clear in order with the draws whatever queue runs it.
std::atomic<bool> g_redirectWanted{false};
bool g_redirectUsedThisFrame = false;
bool g_redirectFramePending = false;
ID3D12Resource* g_redirectTexture = nullptr;
ID3D12DescriptorHeap* g_redirectHeap = nullptr;
std::atomic<UINT64> g_presentCount{0};
// Lists that cleared the texture since their last Reset.
std::vector<ID3D12GraphicsCommandList*> g_redirectClearedLists;
bool RedirectTarget(ID3D12GraphicsCommandList* list, SIZE_T rtv,
                    D3D12_CPU_DESCRIPTOR_HANDLE* ours, bool* clear) {
    const int probe = g_hudProbe.load(std::memory_order_relaxed);
    if (probe != 15 && (probe != 0 || !g_redirectWanted.load(std::memory_order_relaxed))) {
        return false;
    }
    std::lock_guard<std::mutex> lock(g_mutex);
    const auto found = g_views.find(rtv);
    if (found == g_views.end() || !found->second.copied ||
        found->second.width != g_backbufferWidth ||
        found->second.format != DXGI_FORMAT_R16G16B16A16_FLOAT) {
        return false;
    }
    if (g_redirectTexture == nullptr) {
        ID3D12Device* device = nullptr;
        if (FAILED(list->GetDevice(IID_PPV_ARGS(&device)))) return false;
        D3D12_RESOURCE_DESC desc = found->second.resource->GetDesc();
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_CLEAR_VALUE clearValue{};
        clearValue.Format = desc.Format;
        D3D12_DESCRIPTOR_HEAP_DESC heapDesc{};
        heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        heapDesc.NumDescriptors = 1;
        const bool ok =
            SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                      D3D12_RESOURCE_STATE_RENDER_TARGET,
                                                      &clearValue,
                                                      IID_PPV_ARGS(&g_redirectTexture))) &&
            SUCCEEDED(device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&g_redirectHeap)));
        if (ok) {
            // Past our hook: it takes g_mutex, which is held here.
            g_createRtvHook.Original<PFN_CreateRenderTargetView>()(
                device, g_redirectTexture, nullptr,
                g_redirectHeap->GetCPUDescriptorHandleForHeapStart());
        }
        device->Release();
        GVR_INFO("hud split: race HUD texture %llux%u %s",
                 static_cast<unsigned long long>(desc.Width), desc.Height, ok ? "made" : "FAILED");
        if (!ok) return false;
    }
    if (g_redirectHeap == nullptr) return false;
    *ours = g_redirectHeap->GetCPUDescriptorHandleForHeapStart();
    *clear = true;
    for (ID3D12GraphicsCommandList* cleared : g_redirectClearedLists) {
        if (cleared == list) {
            *clear = false;
            break;
        }
    }
    if (*clear) {
        g_redirectClearedLists.push_back(list);
    }
    g_redirectUsedThisFrame = true;
    return true;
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
            bool again = false;
            for (ID3D12GraphicsCommandList* bound : g_uiBoundLists) {
                if (bound == list) {
                    again = true;
                    break;
                }
            }
            if (again) {
                g_fullScreenUiThisFrame = true;
            } else {
                g_uiBoundLists.push_back(list);
            }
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

    if (count == 3 && depth == nullptr && targets != nullptr &&
        g_uiWatch.load(std::memory_order_relaxed) && !g_backbuffers.empty()) {
        std::lock_guard<std::mutex> lock(g_mutex);
        const auto found = g_views.find(targets[0].ptr);
        if (found != g_views.end() && !IsBackbuffer(found->second.resource) &&
            found->second.width == g_backbufferWidth &&
            found->second.height == g_backbufferHeight &&
            found->second.format == DXGI_FORMAT_R8G8B8A8_UNORM) {
            if (g_uiTarget.exchange(found->second.resource) != found->second.resource) {
                GVR_INFO("hud split: game UI target %p (%ux%u)", found->second.resource,
                         found->second.width, found->second.height);
            }
        }
    }

    D3D12_CPU_DESCRIPTOR_HANDLE redirected{};
    bool clearRedirect = false;
    if (count == 1 && targets != nullptr &&
        RedirectTarget(list, targets[0].ptr, &redirected, &clearRedirect)) {
        g_setTargetsHook.Original<PFN_OMSetRenderTargets>()(list, 1, &redirected, TRUE, depth);
        if (clearRedirect) {
            const FLOAT transparent[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            list->ClearRenderTargetView(redirected, transparent, 0, nullptr);
        }
    } else {
        g_setTargetsHook.Original<PFN_OMSetRenderTargets>()(list, count, targets, singleRange,
                                                            depth);
    }
    NoteProbeTargets(list, count >= 1 && targets != nullptr ? targets[0].ptr : 0);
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
    if (ShaderHunterOnDraw(list, vertices) || ProbeSkips(list, vertices)) {
        return;
    }
    ProbeClearBeforeBlit(list);
    if (g_phase.load(std::memory_order_relaxed) == 1) {
        RecordDraw(list, vertices, instances);
    }
    g_drawHook.Original<PFN_DrawInstanced>()(list, vertices, instances, startVertex, startInstance);
}

void STDMETHODCALLTYPE DrawIndexedInstancedDetour(ID3D12GraphicsCommandList* list, UINT indices,
                                                  UINT instances, UINT startIndex, INT baseVertex,
                                                  UINT startInstance) {
    if (ShaderHunterOnDraw(list, indices) || ProbeSkips(list, indices)) {
        return;
    }
    ProbeClearBeforeBlit(list);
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
        GVR_INFO("hud survey: #%03zu list %p -> %s%s%p %ux%u fmt %d x%u%s  %u draws, %llu elements; "
                 "first:%s",
                 i, pass.list, pass.backbuffer ? "BACKBUFFER " : "",
                 pass.target.copied ? "copied " : "", pass.target.resource,
                 pass.target.width, pass.target.height, static_cast<int>(pass.target.format),
                 pass.targetCount, pass.hasDepth ? " +depth" : "", pass.draws,
                 static_cast<unsigned long long>(pass.elements), first);
    }
    GVR_INFO("hud survey: end");
}

// Our texture and RTV for the UI target; false if they cannot be made.
bool EnsureHudObjects(ID3D12GraphicsCommandList* list, ID3D12Resource* ui) {
    const D3D12_RESOURCE_DESC desc = ui->GetDesc();
    ID3D12Device* device = nullptr;
    if (FAILED(list->GetDevice(IID_PPV_ARGS(&device)))) return false;
    bool ok = true;
    if (g_hudTexture == nullptr || g_hudDesc.Width != desc.Width ||
        g_hudDesc.Height != desc.Height || g_hudDesc.Format != desc.Format) {
        g_hudTexture = nullptr;  // leaked, as the scene texture (resizes are rare)
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC hudDesc = desc;
        hudDesc.Flags = D3D12_RESOURCE_FLAG_NONE;
        ok = SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &hudDesc,
                                                       D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                       IID_PPV_ARGS(&g_hudTexture)));
        if (ok) {
            g_hudDesc = desc;
            GVR_INFO("hud split: HUD texture %llux%u format %d",
                     static_cast<unsigned long long>(desc.Width), desc.Height,
                     static_cast<int>(desc.Format));
        }
    }
    if (ok && g_uiRtvHeap == nullptr) {
        D3D12_DESCRIPTOR_HEAP_DESC heapDesc{};
        heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        heapDesc.NumDescriptors = 1;
        ok = SUCCEEDED(device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&g_uiRtvHeap)));
    }
    if (ok && g_uiRtvFor != ui) {
        D3D12_RENDER_TARGET_VIEW_DESC rtv{};
        rtv.Format = desc.Format;
        rtv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
        // Through the original: our own view must not enter the view table.
        g_createRtvHook.Original<PFN_CreateRenderTargetView>()(
            device, ui, &rtv, g_uiRtvHeap->GetCPUDescriptorHandleForHeapStart());
        g_uiRtvFor = ui;
    }
    device->Release();
    return ok;
}

HRESULT STDMETHODCALLTYPE ResetDetour(ID3D12GraphicsCommandList* list,
                                      ID3D12CommandAllocator* allocator,
                                      ID3D12PipelineState* state) {
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        auto& lists = g_redirectClearedLists;
        for (size_t i = 0; i < lists.size(); ++i) {
            if (lists[i] == list) {
                lists[i] = lists.back();
                lists.pop_back();
                break;
            }
        }
        if (lists.size() > 256) lists.clear();  // released lists never reset again
        auto& ui = g_uiBoundLists;
        for (size_t i = 0; i < ui.size(); ++i) {
            if (ui[i] == list) {
                ui[i] = ui.back();
                ui.pop_back();
                break;
            }
        }
        if (ui.size() > 256) ui.clear();
    }
    return g_resetHook.Original<PFN_Reset>()(list, allocator, state);
}

void STDMETHODCALLTYPE ResourceBarrierDetour(ID3D12GraphicsCommandList* list, UINT count,
                                             const D3D12_RESOURCE_BARRIER* barriers) {
    ID3D12Resource* ui = g_uiTarget.load(std::memory_order_relaxed);
    if (ui != nullptr && barriers != nullptr && g_splitWanted.load(std::memory_order_relaxed)) {
        for (UINT i = 0; i < count; ++i) {
            const D3D12_RESOURCE_BARRIER& b = barriers[i];
            static std::atomic<int> seen{0};
            if (b.Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION && b.Transition.pResource == ui &&
                fmvr::log::CountCall(seen) < 12) {
                GVR_INFO("hud split: UI target barrier 0x%x -> 0x%x",
                         static_cast<unsigned>(b.Transition.StateBefore),
                         static_cast<unsigned>(b.Transition.StateAfter));
            }
            if (b.Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION ||
                b.Transition.pResource != ui ||
                b.Transition.StateBefore != D3D12_RESOURCE_STATE_RENDER_TARGET) {
                continue;
            }
            std::lock_guard<std::mutex> lock(g_mutex);
            if (g_hudDoneThisFrame || !EnsureHudObjects(list, ui)) break;
            D3D12_RESOURCE_BARRIER own[2] = {};
            own[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            own[0].Transition.pResource = ui;
            own[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            own[0].Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
            own[0].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
            g_barrierHook.Original<PFN_ResourceBarrier>()(list, 1, own);
            list->CopyResource(g_hudTexture, ui);
            own[0].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
            own[0].Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
            g_barrierHook.Original<PFN_ResourceBarrier>()(list, 1, own);
            const FLOAT transparent[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            list->ClearRenderTargetView(g_uiRtvHeap->GetCPUDescriptorHandleForHeapStart(),
                                        transparent, 0, nullptr);
            g_hudDoneThisFrame = true;
            static std::atomic<int> logged{0};
            if (fmvr::log::CountCall(logged) < 1) {
                GVR_INFO("hud split: HUD taken from the game's UI target (to state 0x%x)",
                         static_cast<unsigned>(b.Transition.StateAfter));
            }
            break;
        }
    }
    g_barrierHook.Original<PFN_ResourceBarrier>()(list, count, barriers);
}

// The same for enhanced barriers: when the game moves the UI target out of
// the RENDER_TARGET layout, take the HUD first.
void STDMETHODCALLTYPE BarrierDetour(ID3D12GraphicsCommandList* list, UINT32 groupCount,
                                     const D3D12_BARRIER_GROUP* groups) {
    ID3D12Resource* ui = g_uiTarget.load(std::memory_order_relaxed);
    if (ui != nullptr && groups != nullptr && g_uiWatch.load(std::memory_order_relaxed)) {
        bool done = false;
        for (UINT32 g = 0; g < groupCount && !done; ++g) {
            if (groups[g].Type != D3D12_BARRIER_TYPE_TEXTURE) continue;
            for (UINT32 i = 0; i < groups[g].NumBarriers && !done; ++i) {
                const D3D12_TEXTURE_BARRIER& b = groups[g].pTextureBarriers[i];
                if (b.pResource != ui) continue;
                static std::atomic<int> seen{0};
                if (fmvr::log::CountCall(seen) < 12) {
                    GVR_INFO("hud split: UI target layout %d -> %d (sync 0x%x -> 0x%x, access "
                             "0x%x -> 0x%x)",
                             static_cast<int>(b.LayoutBefore), static_cast<int>(b.LayoutAfter),
                             static_cast<unsigned>(b.SyncBefore),
                             static_cast<unsigned>(b.SyncAfter),
                             static_cast<unsigned>(b.AccessBefore),
                             static_cast<unsigned>(b.AccessAfter));
                }
                if (b.LayoutBefore != D3D12_BARRIER_LAYOUT_RENDER_TARGET ||
                    b.LayoutAfter == D3D12_BARRIER_LAYOUT_RENDER_TARGET) {
                    continue;
                }
                done = true;
                std::lock_guard<std::mutex> lock(g_mutex);
                if (!g_splitWanted.load(std::memory_order_relaxed) || g_hudDoneThisFrame ||
                    !EnsureHudObjects(list, ui)) {
                    break;
                }
                D3D12_TEXTURE_BARRIER own{};
                own.pResource = ui;
                own.Subresources.IndexOrFirstMipLevel = 0xFFFFFFFF;
                own.SyncBefore = D3D12_BARRIER_SYNC_RENDER_TARGET;
                own.AccessBefore = D3D12_BARRIER_ACCESS_RENDER_TARGET;
                own.LayoutBefore = D3D12_BARRIER_LAYOUT_RENDER_TARGET;
                own.SyncAfter = D3D12_BARRIER_SYNC_COPY;
                own.AccessAfter = D3D12_BARRIER_ACCESS_COPY_SOURCE;
                own.LayoutAfter = D3D12_BARRIER_LAYOUT_COPY_SOURCE;
                D3D12_BARRIER_GROUP group{};
                group.Type = D3D12_BARRIER_TYPE_TEXTURE;
                group.NumBarriers = 1;
                group.pTextureBarriers = &own;
                g_enhancedBarrierHook.Original<PFN_Barrier>()(list, 1, &group);
                list->CopyResource(g_hudTexture, ui);
                own.SyncBefore = D3D12_BARRIER_SYNC_COPY;
                own.AccessBefore = D3D12_BARRIER_ACCESS_COPY_SOURCE;
                own.LayoutBefore = D3D12_BARRIER_LAYOUT_COPY_SOURCE;
                own.SyncAfter = D3D12_BARRIER_SYNC_RENDER_TARGET;
                own.AccessAfter = D3D12_BARRIER_ACCESS_RENDER_TARGET;
                own.LayoutAfter = D3D12_BARRIER_LAYOUT_RENDER_TARGET;
                g_enhancedBarrierHook.Original<PFN_Barrier>()(list, 1, &group);
                const FLOAT transparent[4] = {0.0f, 0.0f, 0.0f, 0.0f};
                list->ClearRenderTargetView(g_uiRtvHeap->GetCPUDescriptorHandleForHeapStart(),
                                            transparent, 0, nullptr);
                g_hudDoneThisFrame = true;
                static std::atomic<int> logged{0};
                if (fmvr::log::CountCall(logged) < 1) {
                    GVR_INFO("hud split: HUD taken from the game's UI target (enhanced barrier, "
                             "to layout %d)", static_cast<int>(b.LayoutAfter));
                }
            }
        }
    }
    g_enhancedBarrierHook.Original<PFN_Barrier>()(list, groupCount, groups);
}

}  // namespace

bool InstallHudSurveyHooks(ID3D12Device* device) {
    g_rtvIncrement = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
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
                                     reinterpret_cast<void*>(&CreateRenderTargetViewDetour)) &&
             g_copyDescriptorsHook.Install(device, kCopyDescriptorsIndex,
                                           reinterpret_cast<void*>(&CopyDescriptorsDetour)) &&
             g_copyDescriptorsSimpleHook.Install(
                 device, kCopyDescriptorsSimpleIndex,
                 reinterpret_cast<void*>(&CopyDescriptorsSimpleDetour)) &&
             g_barrierHook.Install(list, kResourceBarrierIndex,
                                   reinterpret_cast<void*>(&ResourceBarrierDetour)) &&
             g_resetHook.Install(list, kResetIndex, reinterpret_cast<void*>(&ResetDetour));
        ID3D12GraphicsCommandList7* list7 = nullptr;
        if (ok && SUCCEEDED(list->QueryInterface(IID_PPV_ARGS(&list7)))) {
            const bool hooked = g_enhancedBarrierHook.Install(
                list7, kBarrierIndex, reinterpret_cast<void*>(&BarrierDetour));
            GVR_INFO("hud split: enhanced barriers %s", hooked ? "hooked" : "NOT hooked");
            const bool more =
                g_dispatchHook.Install(list7, kDispatchIndex,
                                       reinterpret_cast<void*>(&DispatchDetour)) &&
                g_executeBundleHook.Install(list7, kExecuteBundleIndex,
                                            reinterpret_cast<void*>(&ExecuteBundleDetour)) &&
                g_copyTextureRegionHook.Install(list7, kCopyTextureRegionIndex,
                                                reinterpret_cast<void*>(&CopyTextureRegionDetour)) &&
                g_copyResourceHook.Install(list7, kCopyResourceIndex,
                                           reinterpret_cast<void*>(&CopyResourceDetour)) &&
                g_beginRenderPassHook.Install(list7, kBeginRenderPassIndex,
                                              reinterpret_cast<void*>(&BeginRenderPassDetour)) &&
                g_executeIndirectHook.Install(list7, kExecuteIndirectIndex,
                                              reinterpret_cast<void*>(&ExecuteIndirectDetour)) &&
                g_dispatchMeshHook.Install(list7, kDispatchMeshIndex,
                                           reinterpret_cast<void*>(&DispatchMeshDetour));
            GVR_INFO("hud survey: render pass / indirect / mesh hooks %s", more ? "on" : "FAILED");
            list7->Release();
        } else {
            GVR_INFO("hud split: no ID3D12GraphicsCommandList7");
        }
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

void CycleHudProbe() {
    const int next = (g_hudProbe.load() + 1) % 16;
    g_hudProbe.store(next);
    GVR_INFO("hud probe: %d", next);
}

void* TakeHudTexture() {
    std::lock_guard<std::mutex> lock(g_mutex);
    const bool redirected = g_redirectFramePending && g_redirectTexture != nullptr;
    g_redirectFramePending = false;
    g_hudFramePending = false;  // the 3-target UI layer split is off (kUiLayerSplit)
    return redirected ? g_redirectTexture : nullptr;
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
    {
        // Diagnostic (bounded): Presents the old per-Present count would
        // have called full-screen UI while the per-list rule did not.
        static unsigned differ = 0, frames = 0;
        static std::atomic<int> logged{0};
        differ += (g_uiBindsThisFrame >= 2) != g_fullScreenUiThisFrame ? 1u : 0u;
        if (++frames == 600) {
            if (differ != 0 && fmvr::log::CountCall(logged) < 20) {
                GVR_INFO("hud split: %u of 600 frames had 2+ UI binds across lists only", differ);
            }
            differ = frames = 0;
        }
    }
    g_fullScreenUiPending = g_fullScreenUiThisFrame;
    g_fullScreenUiThisFrame = false;
    g_uiBindsThisFrame = 0;
    g_hudFramePending = g_hudDoneThisFrame;
    g_hudDoneThisFrame = false;
    g_redirectFramePending = g_redirectUsedThisFrame;
    g_redirectUsedThisFrame = false;
    g_redirectWanted.store(wanted);
    // Off: the 3-target pass's RGBA8 target turned out not to hold the race
    // HUD (2026-12-13, xrsim: the HUD stayed in the picture and the layer
    // held a few cockpit details). The race HUD goes to a target whose view
    // is copied between heaps (CopyViews); the split moves there next.
    g_uiWatch.store(kUiLayerSplit && xr12::WantUiWatch());

    g_backbuffers.clear();
    IDXGISwapChain3* swapChain3 = nullptr;
    DXGI_SWAP_CHAIN_DESC desc{};
    if (FAILED(swapChain->GetDesc(&desc)) ||
        FAILED(swapChain->QueryInterface(IID_PPV_ARGS(&swapChain3)))) {
        g_splitWanted.store(false);
        return;
    }
    g_backbufferWidth = desc.BufferDesc.Width;
    g_backbufferHeight = desc.BufferDesc.Height;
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
    g_presentCount.fetch_add(1, std::memory_order_relaxed);
    SplitOnPresent(swapChain);
    const int phase = g_phase.load(std::memory_order_relaxed);
    if (phase == 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_mutex);
    if (phase == 1) {
        WriteReport();
        GVR_INFO("hud survey: %d render passes, %d indirect draws, %d mesh dispatches, %d "
                 "dispatches after a backbuffer bind, %d bundles",
                 g_renderPasses.exchange(0), g_indirect.exchange(0), g_mesh.exchange(0),
                 g_backbufferDispatches.exchange(0), g_bundles.exchange(0));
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
