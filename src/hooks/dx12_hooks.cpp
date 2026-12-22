#include "hooks/dx12_hooks.h"
#include "hooks/window_spoof.h"
#include "hooks/monitor_spoof.h"

#include <windows.h>

#include <d3d12.h>
#include <dxgi1_4.h>

#include <atomic>
#include <cstring>
#include <cmath>
#include <cstdint>
#include <map>
#include <mutex>
#include <set>
#include <string>

#include "hooks/forza_camera_hook.h"
#include "hooks/forza_frame_limit.h"
#include "hooks/frame_probe.h"
#include "proxy/proxy.h"
#include "hooks/dx12_hud_survey.h"
#include "vr12_settings.h"
#include "common/dev_hunt.h"
#include "hooks/dx12_shader_hunter.h"
#include "common/vtable_hook.h"
#include "memory/dx12_camera_transform.h"
#include "openxr/xr_head_tracker.h"
#include "vr12_game.h"
#include "vr12_game_config.h"
#include "ui/overlay12.h"
#include "integrations/upscaler_guides.h"
#include "integrations/afw_inputs.h"
#include "common/util/log.h"

namespace fmvr::hooks12 {
namespace {

// ---------------------------------------------------------------------------
// Vtable slot indices. Derived by hand from the documented COM ancestry
// (IUnknown / IDXGIObject / ID3D12Object / ID3D12DeviceChild are shared
// prefixes), not guessed -- see the comment on each hook install site for the
// full layout each index was counted from.
// ---------------------------------------------------------------------------

// IDXGIFactory: IUnknown(0-2) + IDXGIObject(3-6: SetPrivateData,
// SetPrivateDataInterface, GetPrivateData, GetParent) + EnumAdapters(7) +
// MakeWindowAssociation(8) + GetWindowAssociation(9) + CreateSwapChain(10) +
// CreateSoftwareAdapter(11).
constexpr size_t kCreateSwapChainIndex = 10;

// IDXGIFactory2: ...+ IDXGIFactory1's EnumAdapters1(12)/IsCurrent(13) +
// IsWindowedStereoEnabled(14) + CreateSwapChainForHwnd(15).
constexpr size_t kCreateSwapChainForHwndIndex = 15;

// IDXGISwapChain: IUnknown(0-2) + IDXGIObject(3-6) + GetDevice(7) +
// Present(8).
constexpr size_t kPresentIndex = 8;

// IDXGISwapChain1: IDXGISwapChain ends at GetLastPresentCount(17); then
// GetDesc1(18), GetFullscreenDesc(19), GetHwnd(20), GetCoreWindow(21),
// Present1(22).
constexpr size_t kPresent1Index = 22;

// ID3D12GraphicsCommandList: IUnknown(0-2) + ID3D12Object(3-6: GetPrivateData,
// SetPrivateData, SetPrivateDataInterface, SetName) + GetDevice(7) +
// ID3D12CommandList::GetType(8), then own methods starting at 9 (Close,
// Reset, ClearState, DrawInstanced, DrawIndexedInstanced, Dispatch,
// CopyBufferRegion, CopyTextureRegion, CopyResource, CopyTiles,
// ResolveSubresource, IASetPrimitiveTopology, RSSetViewports,
// RSSetScissorRects, OMSetBlendFactor, OMSetStencilRef, SetPipelineState,
// ResourceBarrier, ExecuteBundle, SetDescriptorHeaps,
// SetComputeRootSignature, SetGraphicsRootSignature,
// SetComputeRootDescriptorTable(31), SetGraphicsRootDescriptorTable(32),
// SetComputeRoot32BitConstant(33), SetGraphicsRoot32BitConstant(34),
// SetComputeRoot32BitConstants(35), SetGraphicsRoot32BitConstants(36),
// SetComputeRootConstantBufferView(37), SetGraphicsRootConstantBufferView(38)).
constexpr size_t kSetGraphicsRootConstantBufferViewIndex = 38;
// Same ancestry, SetGraphicsRootDescriptorTable(32) -- hooked log-only, to
// tell "cbuffer bound via descriptor table instead of root CBV" apart from
// "SetGraphicsRootConstantBufferView isn't being hit at all".
constexpr size_t kSetGraphicsRootDescriptorTableIndex = 32;
// Compute counterparts, one slot earlier each (SetComputeRootDescriptorTable
// at 31, SetComputeRootConstantBufferView at 37) -- see the same method list
// above. Root parameter indices are only meaningful per root signature, and
// the compute root signature can differ entirely from the graphics one, so
// these are tracked as a separate namespace (see DedupeKey).
constexpr size_t kSetComputeRootDescriptorTableIndex = 31;
constexpr size_t kSetComputeRootConstantBufferViewIndex = 37;
// Same method list as above -- SetComputeRoot32BitConstant(33),
// SetGraphicsRoot32BitConstant(34), SetComputeRoot32BitConstants(35),
// SetGraphicsRoot32BitConstants(36). Session-1 next-step: these carry the
// per-draw integer that's the leading hypothesis for a bindless SRV index,
// per plan-legends.md.
constexpr size_t kSetComputeRoot32BitConstantIndex = 33;
constexpr size_t kSetGraphicsRoot32BitConstantIndex = 34;
constexpr size_t kSetComputeRoot32BitConstantsIndex = 35;
constexpr size_t kSetGraphicsRoot32BitConstantsIndex = 36;
// Same method list, counted from the same Close(9) anchor -- Reset is the
// 2nd own method: Close(9), Reset(10). Session 2, round 9: the write test
// hooked from PresentDetour landed after the game's own per-frame camera
// write had already both executed *and* been consumed by that frame's
// rendering -- Present marks end-of-frame, so by the time it fires the next
// frame's camera update has usually already stomped our edit before its
// render ever happens. Reset() is called once per command list at the
// start of a new frame's recording, which is much closer to "after the
// game's camera update, before this frame's render" -- moving the write
// test here to test that ordering theory.
constexpr size_t kResetIndex = 10;
// Same method list, counted from the same Close(9) anchor -- SetPipelineState
// is the 17th own method: Close(9) Reset(10) ClearState(11) DrawInstanced(12)
// DrawIndexedInstanced(13) Dispatch(14) CopyBufferRegion(15)
// CopyTextureRegion(16) CopyResource(17) CopyTiles(18) ResolveSubresource(19)
// IASetPrimitiveTopology(20) RSSetViewports(21) RSSetScissorRects(22)
// OMSetBlendFactor(23) OMSetStencilRef(24) SetPipelineState(25). Session 2:
// tags each cbuffer/SRV dump with the PSO bound at bind time, since a single
// root-signature slot (e.g. compute root=1) turned out to be shared by
// several unrelated dispatches -- PSO identity is what actually distinguishes
// them.
constexpr size_t kSetPipelineStateIndex = 25;

// ID3D12Resource: IUnknown(0-2) + ID3D12Object(3-6) + GetDevice(7) + Map(8).
constexpr size_t kMapIndex = 8;

// ID3D12Device: IUnknown(0-2) + ID3D12Object(3-6) + GetNodeCount(7) +
// CreateCommandQueue(8) + CreateCommandAllocator(9) +
// CreateGraphicsPipelineState(10) + CreateComputePipelineState(11) +
// CreateCommandList(12) + CheckFeatureSupport(13) + CreateDescriptorHeap(14) +
// GetDescriptorHandleIncrementSize(15) + CreateRootSignature(16) +
// CreateConstantBufferView(17) + CreateShaderResourceView(18).
constexpr size_t kCreateDescriptorHeapIndex = 14;
constexpr size_t kCreateConstantBufferViewIndex = 17;
constexpr size_t kCreateShaderResourceViewIndex = 18;

using PFN_CreateSwapChain = HRESULT(STDMETHODCALLTYPE*)(
    IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**);
using PFN_CreateSwapChainForHwnd = HRESULT(STDMETHODCALLTYPE*)(
    IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
    const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**);
using PFN_Present = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using PFN_Present1 = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT,
                                                 const DXGI_PRESENT_PARAMETERS*);
using PFN_SetGraphicsRootConstantBufferView =
    void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT,
                             D3D12_GPU_VIRTUAL_ADDRESS);
using PFN_SetGraphicsRootDescriptorTable =
    void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT,
                             D3D12_GPU_DESCRIPTOR_HANDLE);
using PFN_Map = HRESULT(STDMETHODCALLTYPE*)(ID3D12Resource*, UINT,
                                            const D3D12_RANGE*, void**);
using PFN_CreateDescriptorHeap = HRESULT(STDMETHODCALLTYPE*)(
    ID3D12Device*, const D3D12_DESCRIPTOR_HEAP_DESC*, REFIID, void**);
using PFN_CreateConstantBufferView =
    void(STDMETHODCALLTYPE*)(ID3D12Device*, const D3D12_CONSTANT_BUFFER_VIEW_DESC*,
                             D3D12_CPU_DESCRIPTOR_HANDLE);
using PFN_CreateShaderResourceView =
    void(STDMETHODCALLTYPE*)(ID3D12Device*, ID3D12Resource*,
                             const D3D12_SHADER_RESOURCE_VIEW_DESC*,
                             D3D12_CPU_DESCRIPTOR_HANDLE);
using PFN_SetRoot32BitConstant =
    void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, UINT, UINT);
using PFN_SetRoot32BitConstants =
    void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, UINT, const void*, UINT);
using PFN_SetPipelineState =
    void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12PipelineState*);
using PFN_Reset = HRESULT(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,
                                              ID3D12CommandAllocator*,
                                              ID3D12PipelineState*);

VTableHook g_createSwapChainHook;
VTableHook g_createSwapChainForHwndHook;
VTableHook g_presentHook;
VTableHook g_present1Hook;
VTableHook g_resizeBuffersHook;
VTableHook g_resizeBuffers1Hook;
VTableHook g_setCbvHook;
VTableHook g_setDescTableHook;
VTableHook g_setComputeCbvHook;
VTableHook g_setComputeDescTableHook;
VTableHook g_setRoot32BitConstantHook;
VTableHook g_setRoot32BitConstantsHook;
VTableHook g_setComputeRoot32BitConstantHook;
VTableHook g_setComputeRoot32BitConstantsHook;
VTableHook g_setPipelineStateHook;
VTableHook g_resetHook;
VTableHook g_mapHook;
VTableHook g_createDescriptorHeapHook;
VTableHook g_createCbvHook;
VTableHook g_createSrvHook;

std::atomic<bool> g_presentHooked{false};

// Incremented once per Present call. Used only to pace the redump interval
// below -- not a frame-accurate game clock, just a monotonic tick.
std::atomic<uint64_t> g_frameCounter{0};

// ---------------------------------------------------------------------------
// Constant-buffer sensor. Map() tells us which CPU pointers back which GPU
// virtual addresses; SetGraphicsRootConstantBufferView() tells us which GVAs
// the game actually binds as constant buffers, and at which root parameter
// index. Cross-referencing the two lets us dump real cbuffer contents to the
// log without ever needing a capture tool.
// ---------------------------------------------------------------------------

struct TrackedRange {
    void* cpu;
    UINT64 size;
};

constexpr size_t kMaxTrackedRanges = 8192;
// Session 2, round 2: raw call-count budgeting turned out to be worthless as
// a session-length predictor -- the same 50s-ish wall-clock window burned
// 200000 calls in one play session and 3000000 in another (busier scene,
// ~15x the per-second bind rate). Switched the actual shutoff to
// kMaxDiagnosticFrames (frame-counted, see below) instead; this is now just
// the threshold for how many calls get the early "first N" style logging
// treatment before MaybeDumpConstantBuffer stops bothering to log call #N.
constexpr int kMaxInspectedCalls = 3000000;
// Session 2, round 2: with a *shared* budget, graphics' far higher PSO churn
// (955 distinct graphics root=0 dumps alone in one session) starved out
// compute entirely -- 63 of 64 slots went to graphics, and the one compute
// key that got in wasn't even the interesting one. Split into separate
// per-pipeline budgets so graphics can never crowd out the compute dispatches
// that are the actual lead right now. Graphics stays small (root 0-2 there
// are already characterized as per-object/viewport junk, per session 1); a
// small quota mostly just catches anything genuinely new. Compute gets real
// room.
constexpr size_t kMaxDistinctGraphicsKeys = 32;
constexpr size_t kMaxDistinctComputeKeys = 512;
// Session 2, round 14 (GPU pivot): graphics root=0 alone produced 955
// distinct (pso) dumps in one session (comment above) -- against a shared
// 32-key graphics budget, that means root=0's own PSO churn can exhaust the
// *entire* graphics quota before any other graphics root index (root=1, 2,
// 3+ -- a real per-frame view-matrix candidate would live on one of these,
// not on the per-object root=0 slot) ever gets sampled even once. Root=0 was
// already characterized as per-object world data (session 1/round 4) and
// doesn't need more than a handful of confirmation samples; capping it
// tightly here reserves the rest of kMaxDistinctGraphicsKeys for roots that
// have never actually been observed yet.
constexpr size_t kMaxGraphicsRootZeroKeys = 4;
constexpr UINT64 kMaxDumpBytes = 2048;  // 512 floats -- comfortably covers a
                                        // GRID-2019-sized g_scene (~4 KB) in
                                        // two dumps if it turns out split.
// Session 2: a key used to dump once and then go silent forever, which made
// it impossible to tell a static (shadow-cascade/reflection-probe) matrix
// apart from the real, camera-moving view/projection just by comparing one
// sample. ~3s at 60fps -- frequent enough to catch a head-turn, rare enough
// not to flood the log over a multi-minute session.
//
// Session 2, round 2: applying this to *every* key unconditionally doesn't
// scale once the per-pipeline budgets above are large enough to hold
// hundreds of keys -- that's hundreds of keys x a redump every ~3s x a
// multi-minute session, most of which are graphics per-object junk nobody
// will ever read. Redump is now reserved for keys that pattern-matched as a
// plausible projection matrix on their first dump (see
// LooksLikeProjectionMatrix / g_watchedKeys below); everything else dumps
// once and goes quiet, same as the original session-1 behavior.
constexpr uint64_t kRedumpIntervalFrames = 180;
// Session 2, round 2: replaces kMaxInspectedCalls as the actual diagnostics
// shutoff, in units of Present() calls instead of raw bind-call count, since
// the latter swung 15x between two play sessions of similar wall-clock
// length. ~120000 frames is generously 15-20 minutes even at a high
// observed framerate (~120-350fps varied across sessions) -- plenty for a
// deliberate camera-angle-holding test.
constexpr uint64_t kMaxDiagnosticFrames = 120000;

// Session 2: real play showed a single (pipeline, rootParameterIndex) pair
// -- e.g. "compute root=1" -- aliases several unrelated dispatches (main-
// camera culling, a shadow cascade or mirror with its own near/far, a
// completely unrelated post-process step all happened to share root=1).
// Folding the bound PSO pointer into the key is what actually distinguishes
// them: same root slot, different PSO, different key, tracked/redumped
// independently. Packed into 64 bits rather than a struct so the existing
// std::set<UINT>/std::map<UINT, ...> machinery below barely has to change:
// bit 56 = compute flag, bits 48-55 = root parameter index (plenty -- root
// signatures rarely exceed a handful of parameters), bits 0-47 = the PSO
// pointer's low 48 bits (real x64 user-mode addresses fit in 48 bits, so
// this is collision-free in practice, not just "good enough").
using DumpKey = uint64_t;
constexpr uint64_t kDumpKeyComputeBit = 1ull << 56;
DumpKey DedupeKey(bool isCompute, UINT rootParameterIndex, const void* pso) {
    const uint64_t psoBits =
        reinterpret_cast<uintptr_t>(pso) & 0x0000FFFFFFFFFFFFull;
    const uint64_t rootBits = (static_cast<uint64_t>(rootParameterIndex) & 0xFFull) << 48;
    const uint64_t pipelineBit = isCompute ? kDumpKeyComputeBit : 0ull;
    return pipelineBit | rootBits | psoBits;
}

std::mutex g_diagMutex;
std::map<D3D12_GPU_VIRTUAL_ADDRESS, TrackedRange> g_trackedRanges;
// Split by pipeline so a room check ("is there space for a new key") can be
// applied per-pipeline -- see kMaxDistinctGraphicsKeys/kMaxDistinctComputeKeys
// above. A key's own bit 56 says which set it belongs to.
std::set<DumpKey> g_dumpedGraphicsKeys;
std::set<DumpKey> g_dumpedComputeKeys;
// Keys that pattern-matched as a plausible projection matrix on first dump --
// these are the only ones eligible for periodic redump (see
// kRedumpIntervalFrames above). Everything else dumps once, permanently.
std::set<DumpKey> g_watchedKeys;
std::map<DumpKey, uint64_t> g_lastDumpFrame;  // key -> frame of last successful dump.
// Per-command-list "last PSO set" -- updated by SetPipelineStateDetour, read
// by the root-CBV/descriptor-table detours so each dump can be tagged with
// what was actually executing. Not reset on ID3D12GraphicsCommandList::Reset
// (unhooked) -- a very short-lived staleness window (between Reset and the
// list's first real SetPipelineState) is an acceptable diagnostic gap here,
// not worth another hook for.
std::map<ID3D12GraphicsCommandList*, ID3D12PipelineState*> g_currentPso;
// Off since round 23: the Phase 0 questions these sensors answered are closed,
// they read game-owned mapped buffers on the render path (a crash in an
// immersive race ended mid-dump), and they grow forzavr.log by ~100 MB an hour.
// Set to true to get the dumps back.
std::atomic<bool> g_diagnosticsActive{false};
std::atomic<int> g_inspectedCalls{0};

void TrackResource(ID3D12Resource* resource, void* cpu) {
    const D3D12_GPU_VIRTUAL_ADDRESS gva = resource->GetGPUVirtualAddress();
    if (gva == 0) {
        return;  // Not a buffer (e.g. a texture) -- no GPU VA, not CBV-bindable.
    }
    const D3D12_RESOURCE_DESC desc = resource->GetDesc();

    static std::atomic<int> logged{0};
    const int count = fmvr::log::CountCall(logged);
    if (count < 8) {
        GVR_INFO("Map() #%d: gva=0x%llx cpu=%p size=%llu", count,
                 static_cast<unsigned long long>(gva), cpu,
                 static_cast<unsigned long long>(desc.Width));
    }

    std::lock_guard<std::mutex> lock(g_diagMutex);
    if (g_trackedRanges.size() >= kMaxTrackedRanges) {
        return;
    }
    g_trackedRanges[gva] = TrackedRange{cpu, desc.Width};
}

void DumpFloats(const char* pipeline, UINT rootParameterIndex, const uint8_t* data,
                UINT64 bytes) {
    const float* floats = reinterpret_cast<const float*>(data);
    const UINT64 groups = bytes / 16;  // 4 floats per logged line.
    for (UINT64 g = 0; g < groups; ++g) {
        const float* f = floats + g * 4;
        GVR_INFO("  %s root=%u +%4llu: % .6f % .6f % .6f % .6f", pipeline,
                 rootParameterIndex, static_cast<unsigned long long>(g * 16), f[0],
                 f[1], f[2], f[3]);
    }
}

// Finds the tracked range containing `gva`, if any. Caller holds g_diagMutex.
bool FindContaining(D3D12_GPU_VIRTUAL_ADDRESS gva, D3D12_GPU_VIRTUAL_ADDRESS* outBase,
                    TrackedRange* outRange) {
    auto it = g_trackedRanges.upper_bound(gva);
    if (it == g_trackedRanges.begin()) {
        return false;
    }
    --it;
    if (gva < it->first || gva >= it->first + it->second.size) {
        return false;
    }
    *outBase = it->first;
    *outRange = it->second;
    return true;
}

// Session 2, round 2: matches the shape confirmed by hand against real
// captures -- row0=[x,0,0,0], row1=[0,y,0,0], row2=[~0,~0,z,+-1],
// row3=[0,0,w,0] -- a reversed-Z/infinite-far D3D perspective projection
// matrix (see plan-legends.md's "Session 2 progress" for the worked
// example). row2's first two columns are allowed a little slack (+-0.05)
// rather than requiring exactly zero, since real captures showed TAA-jitter
// -or-rotation-leakage noise there; that's the whole point of finding these
// automatically instead of eyeballing a fixed offset.
constexpr float kProjMatrixZeroEps = 0.05f;
constexpr float kProjMatrixMinScale = 0.05f;   // cot(87.7 deg) -- ultra-wide FOV floor.
constexpr float kProjMatrixMaxScale = 50.0f;   // cot(1.1 deg) -- telephoto/zoom ceiling.

bool NearZero(float v, float eps) { return std::fabs(v) <= eps; }

bool LooksLikeProjectionMatrix(const float* row0) {
    const float* row1 = row0 + 4;
    const float* row2 = row1 + 4;
    const float* row3 = row2 + 4;

    if (!NearZero(row0[1], kProjMatrixZeroEps) || !NearZero(row0[2], kProjMatrixZeroEps) ||
        !NearZero(row0[3], kProjMatrixZeroEps)) {
        return false;
    }
    if (row0[0] < kProjMatrixMinScale || row0[0] > kProjMatrixMaxScale) {
        return false;
    }
    if (!NearZero(row1[0], kProjMatrixZeroEps) || !NearZero(row1[2], kProjMatrixZeroEps) ||
        !NearZero(row1[3], kProjMatrixZeroEps)) {
        return false;
    }
    if (row1[1] < kProjMatrixMinScale || row1[1] > kProjMatrixMaxScale) {
        return false;
    }
    if (std::fabs(row2[0]) > kProjMatrixZeroEps || std::fabs(row2[1]) > kProjMatrixZeroEps) {
        return false;
    }
    if (std::fabs(std::fabs(row2[3]) - 1.0f) > 0.02f) {
        return false;  // Homogeneous-w row should end in (close to) +-1.
    }
    if (!NearZero(row3[0], kProjMatrixZeroEps) || !NearZero(row3[1], kProjMatrixZeroEps) ||
        !NearZero(row3[3], kProjMatrixZeroEps)) {
        return false;
    }
    if (row3[2] < 0.0f || row3[2] > 100.0f) {
        return false;  // Near-plane distance -- generous upper bound, still
                       // rules out garbage.
    }
    return true;
}

// Scans every 4-float-aligned row boundary in a dumped buffer for a 4-row
// window matching LooksLikeProjectionMatrix. Returns the byte offset of the
// match (relative to `data`) via `outByteOffset` on success.
bool ScanForProjectionMatrix(const uint8_t* data, UINT64 bytes, UINT64* outByteOffset) {
    const float* floats = reinterpret_cast<const float*>(data);
    const UINT64 totalFloats = bytes / sizeof(float);
    if (totalFloats < 16) {
        return false;
    }
    for (UINT64 i = 0; i + 16 <= totalFloats; i += 4) {
        if (LooksLikeProjectionMatrix(floats + i)) {
            *outByteOffset = i * sizeof(float);
            return true;
        }
    }
    return false;
}

// Session 2, round 14 (GPU pivot): LooksLikeProjectionMatrix above
// deliberately *rejects* row2[0]/row2[1] rotation leakage as noise (that's
// what made round 4's find conclusively a pure, camera-orientation-free
// projection matrix) -- which means it can never match a view or
// view-projection matrix, by construction. This is the complementary
// heuristic: hunt for an orthonormal *rotating* upper-left 3x3 block
// instead of a sparse near-diagonal one, explicitly rejecting the
// near-identity case already characterized as per-object world junk
// (session 1/round 4, graphics root=0) so it doesn't just re-flag known
// noise.
constexpr float kOrientationOrthoEps = 0.03f;         // length-1 / dot-0 tolerance.
constexpr float kOrientationIdentitySkipEps = 0.05f;  // off-diagonal floor to not be "basically identity".
constexpr float kOrientationMaxTranslation = 1.0e6f;  // sanity bound only, not a real filter --
                                                       // could be a large world position or a
                                                       // small view-space dot-product offset.

float Dot3(const float* a, const float* b) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

bool LooksLikeOrientationMatrix(const float* row0) {
    const float* row1 = row0 + 4;
    const float* row2 = row1 + 4;
    const float* row3 = row2 + 4;

    // The three basis rows should each be unit length...
    const float len0 = std::sqrt(Dot3(row0, row0));
    const float len1 = std::sqrt(Dot3(row1, row1));
    const float len2 = std::sqrt(Dot3(row2, row2));
    if (!NearZero(len0 - 1.0f, kOrientationOrthoEps) ||
        !NearZero(len1 - 1.0f, kOrientationOrthoEps) ||
        !NearZero(len2 - 1.0f, kOrientationOrthoEps)) {
        return false;
    }
    // ...and mutually perpendicular.
    if (!NearZero(Dot3(row0, row1), kOrientationOrthoEps) ||
        !NearZero(Dot3(row0, row2), kOrientationOrthoEps) ||
        !NearZero(Dot3(row1, row2), kOrientationOrthoEps)) {
        return false;
    }
    // Reject the near-identity case -- not what we're hunting for here.
    const bool looksIdentity =
        NearZero(row0[0] - 1.0f, kOrientationIdentitySkipEps) &&
        NearZero(row1[1] - 1.0f, kOrientationIdentitySkipEps) &&
        NearZero(row2[2] - 1.0f, kOrientationIdentitySkipEps) &&
        NearZero(row0[1], kOrientationIdentitySkipEps) &&
        NearZero(row0[2], kOrientationIdentitySkipEps) &&
        NearZero(row1[2], kOrientationIdentitySkipEps);
    if (looksIdentity) {
        return false;
    }
    // Affine: last column (0,0,0,1) in this row-major/row-vector convention
    // -- same shape LooksLikeProjectionMatrix already assumes for its own
    // row3, and matches round 13's live CE find of a "(x, y, z, 1.00)"
    // homogeneous position row.
    if (!NearZero(row0[3], kProjMatrixZeroEps) || !NearZero(row1[3], kProjMatrixZeroEps) ||
        !NearZero(row2[3], kProjMatrixZeroEps)) {
        return false;
    }
    if (std::fabs(std::fabs(row3[3]) - 1.0f) > 0.02f) {
        return false;
    }
    for (int i = 0; i < 3; ++i) {
        if (!std::isfinite(row3[i]) || std::fabs(row3[i]) > kOrientationMaxTranslation) {
            return false;
        }
    }
    return true;
}

// Same scan strategy as ScanForProjectionMatrix, against the orientation
// heuristic instead.
bool ScanForOrientationMatrix(const uint8_t* data, UINT64 bytes, UINT64* outByteOffset) {
    const float* floats = reinterpret_cast<const float*>(data);
    const UINT64 totalFloats = bytes / sizeof(float);
    if (totalFloats < 16) {
        return false;
    }
    for (UINT64 i = 0; i + 16 <= totalFloats; i += 4) {
        if (LooksLikeOrientationMatrix(floats + i)) {
            *outByteOffset = i * sizeof(float);
            return true;
        }
    }
    return false;
}

// True if `key` is either brand new (and there's still room under its
// pipeline's budget) or is a watched (pattern-matched) key last successfully
// dumped more than kRedumpIntervalFrames ago. A key that was already dumped
// once but never pattern-matched is done forever -- see the comment on
// kRedumpIntervalFrames for why. Caller holds g_diagMutex.
bool ShouldAttemptDump(DumpKey key) {
    const bool isCompute = (key & kDumpKeyComputeBit) != 0;
    auto& dumpedSet = isCompute ? g_dumpedComputeKeys : g_dumpedGraphicsKeys;

    if (dumpedSet.count(key) == 0) {
        if (!isCompute && ((key >> 48) & 0xFFull) == 0) {
            // Root=0: apply the tight sub-cap instead of the shared
            // per-pipeline budget -- see kMaxGraphicsRootZeroKeys.
            size_t rootZeroCount = 0;
            for (const DumpKey k : dumpedSet) {
                if (((k >> 48) & 0xFFull) == 0) {
                    ++rootZeroCount;
                }
            }
            return rootZeroCount < kMaxGraphicsRootZeroKeys;
        }
        const size_t cap = isCompute ? kMaxDistinctComputeKeys : kMaxDistinctGraphicsKeys;
        return dumpedSet.size() < cap;
    }
    if (g_watchedKeys.count(key) == 0) {
        return false;  // Dumped once, didn't pattern-match -- done forever.
    }
    const auto it = g_lastDumpFrame.find(key);
    return it == g_lastDumpFrame.end() ||
           g_frameCounter.load(std::memory_order_relaxed) - it->second >=
               kRedumpIntervalFrames;
}

// Looks up the PSO last set on `list` via SetPipelineState. Takes its own
// short lock rather than requiring callers to already hold g_diagMutex, so
// it can be called from the detours before they enter their own critical
// section.
void* GetCurrentPso(ID3D12GraphicsCommandList* list) {
    std::lock_guard<std::mutex> lock(g_diagMutex);
    const auto it = g_currentPso.find(list);
    return it != g_currentPso.end() ? it->second : nullptr;
}

// Dedupes on (pipeline, rootParameterIndex, pso) with a periodic redump (see
// kRedumpIntervalFrames) for keys that pattern-match as a plausible
// projection matrix, so a single play session can capture multiple
// timestamped samples of the same buffer -- e.g. to check whether it moves
// when the camera turns. Resolves gva against tracked Map() ranges and dumps
// if found. Caller holds g_diagMutex. Returns true if a dump happened this
// call, or one already had for this key and it's not time to redump yet.
bool TryDumpGva(const char* pipeline, UINT rootParameterIndex, void* pso,
                D3D12_GPU_VIRTUAL_ADDRESS gva) {
    const DumpKey key = DedupeKey(pipeline[0] == 'c', rootParameterIndex, pso);
    const bool isCompute = (key & kDumpKeyComputeBit) != 0;
    auto& dumpedSet = isCompute ? g_dumpedComputeKeys : g_dumpedGraphicsKeys;
    if (!ShouldAttemptDump(key)) {
        return dumpedSet.count(key) != 0;
    }

    D3D12_GPU_VIRTUAL_ADDRESS base = 0;
    TrackedRange range{};
    if (!FindContaining(gva, &base, &range)) {
        return false;
    }

    const UINT64 offset = gva - base;
    const UINT64 available = range.size - offset;
    const UINT64 dumpBytes = available < kMaxDumpBytes ? available : kMaxDumpBytes;
    if (dumpBytes < 16) {
        return false;  // Not even one 4-float line's worth.
    }

    dumpedSet.insert(key);
    g_lastDumpFrame[key] = g_frameCounter.load(std::memory_order_relaxed);

    GVR_INFO(
        "buffer dump: %s root=%u pso=%p gva=0x%llx base=0x%llx offset=%llu "
        "resourceSize=%llu dumping=%llu bytes frame=%llu",
        pipeline, rootParameterIndex, pso, static_cast<unsigned long long>(gva),
        static_cast<unsigned long long>(base),
        static_cast<unsigned long long>(offset),
        static_cast<unsigned long long>(range.size),
        static_cast<unsigned long long>(dumpBytes),
        static_cast<unsigned long long>(g_lastDumpFrame[key]));

    const uint8_t* cpu = reinterpret_cast<const uint8_t*>(range.cpu) + offset;
    DumpFloats(pipeline, rootParameterIndex, cpu, dumpBytes);

    UINT64 matchOffset = 0;
    if (ScanForProjectionMatrix(cpu, dumpBytes, &matchOffset)) {
        const float* m = reinterpret_cast<const float*>(cpu + matchOffset);
        constexpr float kRadToDeg = 180.0f / 3.14159265358979323846f;
        const float fovXDeg = 2.0f * std::atan(1.0f / m[0]) * kRadToDeg;
        const float fovYDeg = 2.0f * std::atan(1.0f / m[5]) * kRadToDeg;
        GVR_INFO(
            "  ^ looks like a projection matrix at +%llu: xScale=%.6f "
            "yScale=%.6f near=%.6f fovX~=%.1f fovY~=%.1f -- watching this key "
            "for redump",
            static_cast<unsigned long long>(matchOffset), m[0], m[5], m[14],
            fovXDeg, fovYDeg);
        g_watchedKeys.insert(key);
    }

    UINT64 orientationOffset = 0;
    if (ScanForOrientationMatrix(cpu, dumpBytes, &orientationOffset)) {
        const float* m = reinterpret_cast<const float*>(cpu + orientationOffset);
        GVR_INFO(
            "  ^ looks like an orientation/view matrix at +%llu: "
            "row0=(% .6f % .6f % .6f) row1=(% .6f % .6f % .6f) "
            "row2=(% .6f % .6f % .6f) translation=(% .6f % .6f % .6f) -- "
            "watching this key for redump",
            static_cast<unsigned long long>(orientationOffset), m[0], m[1], m[2], m[4],
            m[5], m[6], m[8], m[9], m[10], m[12], m[13], m[14]);
        g_watchedKeys.insert(key);
    }

    return true;
}

// Session 2, round 15: held-key override test, same methodology as the
// CPU-side write test (dx12_camera_probe.cpp's F9 test) -- while F9 is down,
// scan any bound buffer on the three root sites round 14 flagged as holding
// real per-object orientation data (graphics root=2, compute root=0/1) for
// an orientation-matrix match, and if found, nudge its translation by an
// obvious, unmistakable amount every time it's rebound. The goal isn't a
// usable camera write yet -- it's confirming *which* on-screen object (if
// any) this data actually drives, the same "hold F9, watch what happens"
// validate-by-effect step every previous round's real finding came from.
// Deliberately NOT gated by kMaxDiagnosticFrames/kMaxInspectedCalls -- those
// govern the read-only logging budget/window, not this test, which needs to
// keep firing for as long as the key's held regardless of how much of the
// diagnostic session has elapsed.
bool IsOverrideTestRoot(const char* pipeline, UINT rootParameterIndex) {
    const bool isCompute = pipeline[0] == 'c';
    if (!isCompute && rootParameterIndex == 2) {
        return true;  // graphics root=2
    }
    if (isCompute && (rootParameterIndex == 0 || rootParameterIndex == 1)) {
        return true;  // compute root=0, compute root=1
    }
    return false;
}

// F10, not F9 -- F9 is already the CPU-side write test's key
// (dx12_camera_probe.cpp), which is still active in this build. Sharing a
// key made round 15's first test result ambiguous: the pre-existing F9
// hook's own effect (round 12's nameplate-hiding) fired and was mistaken
// for this test's, while this test's own scan found zero matches that
// whole session (see plan-legends.md, round 15) -- plausibly because the
// F9 hook corrupts the source data before this GPU-side buffer gets built
// from it each frame. A distinct key is needed to test this independently.
constexpr int kOverrideTestKey = VK_F10;
// Step key: advances which single per-frame orientation match F10 nudges.
// See the "one object per frame" note on ShouldAttemptOverrideForTest.
constexpr int kOverrideStepKey = VK_F11;
std::atomic<bool> g_overrideKeyWasDown{false};
std::atomic<bool> g_overrideStepKeyWasDown{false};

// Round 15 first working test nudged *every* matched matrix every frame (all
// cars/passes at once): both choppy (thousands of orthonormality scans +
// writes/sec) and non-isolating (can't tell which object reacted). This
// selects a single match to nudge -- the g_overrideTargetIndex-th
// orientation match in draw order each frame -- so exactly one object moves
// and the frame's work stops as soon as that one nudge lands. F11 steps the
// index, so the user can walk candidate objects one at a time and map which
// index drives which on-screen car. Draw order isn't guaranteed identical
// frame-to-frame (culling/sort can shuffle it), so a given index may not
// pin the *same* object indefinitely -- good enough for "step until my car
// jumps"; if it proves too unstable, the next refinement is targeting by
// PSO (stable per-object identity, per round 14) instead of by draw index.
std::atomic<int> g_overrideTargetIndex{0};

// The frame we've already landed this frame's single nudge on. Once set to
// the current frame, the lock-free gate below short-circuits every further
// bind that frame -- no lock, no scan -- which is what keeps the cost (and
// the choppiness) down to one handled match per frame.
std::atomic<uint64_t> g_overrideHandledFrame{UINT64_MAX};

// Per-frame draw-order cursor for matched orientation buffers. Guarded by
// g_diagMutex (only touched inside ApplyOverrideOrientationForTest, which
// the caller enters under the lock). g_overrideMaxMatchIndex tracks the
// highest cursor reached since the last F10 engage, so the release log can
// report the valid index range to step through.
uint64_t g_overrideCursorFrame = UINT64_MAX;
int g_overrideMatchCursor = 0;
std::atomic<int> g_overrideMaxMatchIndex{0};

std::atomic<uint64_t> g_overrideAttempts{0};
std::atomic<uint64_t> g_overrideApplied{0};

void ResetOverrideCounters() {
    g_overrideAttempts.store(0, std::memory_order_relaxed);
    g_overrideApplied.store(0, std::memory_order_relaxed);
    g_overrideMaxMatchIndex.store(0, std::memory_order_relaxed);
}

// Checks the key state and root filter -- all lock-free -- before the caller
// bothers taking g_diagMutex, so the common case (key not held) costs one
// GetAsyncKeyState call on the hot bind-call path instead of a mutex
// acquisition on every single call for the entire session. Also short-
// circuits once this frame's single nudge has already landed (see
// g_overrideHandledFrame), so the scan work stops after one match/frame.
//
// F11 (step key) is handled here too, on its own edge, regardless of F10
// state -- it just advances g_overrideTargetIndex so the user can walk the
// per-frame matches one object at a time.
bool ShouldAttemptOverrideForTest(const char* pipeline, UINT rootParameterIndex) {
    const bool step = (::GetAsyncKeyState(kOverrideStepKey) & 0x8000) != 0;
    if (step && !g_overrideStepKeyWasDown.exchange(true, std::memory_order_relaxed)) {
        const int idx = g_overrideTargetIndex.fetch_add(1, std::memory_order_relaxed) + 1;
        GVR_INFO("orientation override test: F11 step -> target index %d", idx);
    } else if (!step) {
        g_overrideStepKeyWasDown.store(false, std::memory_order_relaxed);
    }

    const bool down = (::GetAsyncKeyState(kOverrideTestKey) & 0x8000) != 0;
    const bool wasDown = g_overrideKeyWasDown.exchange(down, std::memory_order_relaxed);
    if (down != wasDown) {
        if (down) {
            ResetOverrideCounters();
            GVR_INFO("orientation override test: F10 engaged (target index %d)",
                     g_overrideTargetIndex.load(std::memory_order_relaxed));
        } else {
            GVR_INFO(
                "orientation override test: F10 released -- target index %d, "
                "attempts=%llu applied=%llu, matches/frame reached ~%d "
                "(valid step range 0..%d)",
                g_overrideTargetIndex.load(std::memory_order_relaxed),
                static_cast<unsigned long long>(g_overrideAttempts.load(std::memory_order_relaxed)),
                static_cast<unsigned long long>(g_overrideApplied.load(std::memory_order_relaxed)),
                g_overrideMaxMatchIndex.load(std::memory_order_relaxed),
                g_overrideMaxMatchIndex.load(std::memory_order_relaxed) > 0
                    ? g_overrideMaxMatchIndex.load(std::memory_order_relaxed) - 1
                    : 0);
        }
    }
    if (!down) {
        return false;
    }

    // This frame's one nudge already landed -- skip all further work (no
    // lock, no scan) until the next frame opens the gate again.
    if (g_overrideHandledFrame.load(std::memory_order_relaxed) ==
        g_frameCounter.load(std::memory_order_relaxed)) {
        return false;
    }

    return IsOverrideTestRoot(pipeline, rootParameterIndex);
}

// Returns true if it actually wrote to a matched matrix, so the caller can
// stop after the first applied slot per bind. Caller holds g_diagMutex.
bool ApplyOverrideOrientationForTest(const char* pipeline, UINT rootParameterIndex,
                                     D3D12_GPU_VIRTUAL_ADDRESS gva) {
    g_overrideAttempts.fetch_add(1, std::memory_order_relaxed);

    D3D12_GPU_VIRTUAL_ADDRESS base = 0;
    TrackedRange range{};
    if (!FindContaining(gva, &base, &range)) {
        return false;
    }
    const UINT64 offset = gva - base;
    const UINT64 available = range.size - offset;
    const UINT64 scanBytes = available < kMaxDumpBytes ? available : kMaxDumpBytes;
    if (scanBytes < 16) {
        return false;
    }

    uint8_t* cpu = reinterpret_cast<uint8_t*>(range.cpu) + offset;
    UINT64 matchOffset = 0;
    if (!ScanForOrientationMatrix(cpu, scanBytes, &matchOffset)) {
        return false;
    }

    // This is the (cursor)-th orientation match in draw order this frame.
    // Only the target index gets nudged; the rest just advance the cursor so
    // the caller keeps scanning to reach the target. Caller holds g_diagMutex,
    // so the plain (non-atomic) cursor/frame globals are safe here.
    const uint64_t frame = g_frameCounter.load(std::memory_order_relaxed);
    if (g_overrideCursorFrame != frame) {
        g_overrideCursorFrame = frame;
        g_overrideMatchCursor = 0;
    }
    const int matchIndex = g_overrideMatchCursor++;
    if (matchIndex + 1 > g_overrideMaxMatchIndex.load(std::memory_order_relaxed)) {
        g_overrideMaxMatchIndex.store(matchIndex + 1, std::memory_order_relaxed);
    }
    if (matchIndex != g_overrideTargetIndex.load(std::memory_order_relaxed)) {
        return false;  // Not our target this frame -- keep scanning for it.
    }

    // +2000 on the translation's Y component -- large enough that an
    // affected object launching skyward (or vanishing off-screen) is
    // unmistakable, unlike a subtle nudge that could be missed or blamed on
    // normal camera shake.
    float* m = reinterpret_cast<float*>(cpu + matchOffset);
    m[13] += 2000.0f;

    // This frame's single nudge has landed -- the lock-free gate skips every
    // further bind this frame.
    g_overrideHandledFrame.store(frame, std::memory_order_relaxed);

    const uint64_t applied = g_overrideApplied.fetch_add(1, std::memory_order_relaxed);
    if ((applied % 60) == 0) {
        GVR_INFO(
            "orientation override test: nudged index %d -- %s root=%u gva=0x%llx +%llu",
            matchIndex, pipeline, rootParameterIndex,
            static_cast<unsigned long long>(gva),
            static_cast<unsigned long long>(matchOffset));
    }
    return true;
}

void MaybeDumpConstantBuffer(const char* pipeline, UINT rootParameterIndex, void* pso,
                             D3D12_GPU_VIRTUAL_ADDRESS bufferLocation) {
    if (ShouldAttemptOverrideForTest(pipeline, rootParameterIndex)) {
        std::lock_guard<std::mutex> overrideLock(g_diagMutex);
        ApplyOverrideOrientationForTest(pipeline, rootParameterIndex, bufferLocation);
    }

    const int inspected = fmvr::log::CountCall(g_inspectedCalls);
    if (inspected < 8) {
        GVR_INFO("SetXRootConstantBufferView() #%d: %s root=%u pso=%p gva=0x%llx",
                 inspected, pipeline, rootParameterIndex, pso,
                 static_cast<unsigned long long>(bufferLocation));
    }
    // Frame-counted, not call-counted -- see kMaxDiagnosticFrames.
    const uint64_t frame = g_frameCounter.load(std::memory_order_relaxed);
    if (frame >= kMaxDiagnosticFrames) {
        bool expected = true;
        if (g_diagnosticsActive.compare_exchange_strong(expected, false,
                                                         std::memory_order_relaxed)) {
            GVR_INFO("dx12 cbuffer sensor: %llu-frame diagnostic window elapsed, stopping",
                     static_cast<unsigned long long>(kMaxDiagnosticFrames));
        }
        return;
    }
    if (inspected >= kMaxInspectedCalls) {
        return;  // Stop logging/dumping this particular call without tearing
                 // the whole sensor down -- kMaxDiagnosticFrames above is
                 // what actually ends the session now; this is just a
                 // sanity backstop against a pathological bind-call storm.
    }

    std::lock_guard<std::mutex> lock(g_diagMutex);
    TryDumpGva(pipeline, rootParameterIndex, pso, bufferLocation);
}

// ---------------------------------------------------------------------------
// Descriptor-table cross-reference. Root descriptor tables point at a
// descriptor *heap slot*, not directly at a resource, so following one back
// to an actual cbuffer needs two more pieces: which heap a GPU handle belongs
// to (from CreateDescriptorHeap), and which slots in that heap were written
// as a CBV pointing at which GVA (from CreateConstantBufferView). Only then
// can a slot be cross-referenced against g_trackedRanges the same way a root
// CBV's GVA is.
// ---------------------------------------------------------------------------

struct HeapInfo {
    D3D12_CPU_DESCRIPTOR_HANDLE cpuStart;
    D3D12_GPU_DESCRIPTOR_HANDLE gpuStart;
    UINT increment;
    UINT count;
};

struct CbvEntry {
    D3D12_GPU_VIRTUAL_ADDRESS gva;
    UINT sizeInBytes;
};

// Session-1 next-step #2: mirrors CbvEntry, but for buffer-typed SRVs. Only
// D3D12_SRV_DIMENSION_BUFFER views on a resource that actually has a GPU
// virtual address (i.e. a buffer, not a texture) are candidates -- a
// structured/bindless buffer indexed in the shader is exactly what a
// per-frame view/projection array would look like if it isn't a plain CBV.
// `byteOffset` folds in Buffer.FirstElement * element stride so the stored
// value is ready to add straight onto `gva`, same shape as a CbvEntry's raw
// BufferLocation.
struct SrvEntry {
    D3D12_GPU_VIRTUAL_ADDRESS gva;
    UINT64 byteOffset;
    UINT64 byteSize;
    UINT elementStride;
};

constexpr size_t kMaxHeaps = 256;
constexpr size_t kMaxCbvEntries = 65536;
constexpr size_t kMaxSrvEntries = 65536;
constexpr UINT kMaxTableScanSlots = 32;  // How far past a table's base handle
                                         // to look for a CBV/SRV, in case the
                                         // interesting one isn't the table's
                                         // first descriptor.

std::map<UINT64, HeapInfo> g_heapsByCpuStart;
std::map<UINT64, HeapInfo> g_heapsByGpuStart;
std::map<UINT64, CbvEntry> g_cbvByGpuPtr;
std::map<UINT64, SrvEntry> g_srvByGpuPtr;

// Finds the heap containing `handlePtr` in `heaps`, if any. Caller holds
// g_diagMutex.
bool FindHeap(const std::map<UINT64, HeapInfo>& heaps, UINT64 handlePtr,
             HeapInfo* outHeap) {
    auto it = heaps.upper_bound(handlePtr);
    if (it == heaps.begin()) {
        return false;
    }
    --it;
    const UINT64 heapEnd = it->first + static_cast<UINT64>(it->second.increment) *
                                           it->second.count;
    if (handlePtr < it->first || handlePtr >= heapEnd) {
        return false;
    }
    *outHeap = it->second;
    return true;
}

void TrackDescriptorHeap(ID3D12DescriptorHeap* heap,
                         const D3D12_DESCRIPTOR_HEAP_DESC& desc, UINT increment) {
    // Only shader-visible CBV_SRV_UAV heaps can be bound via
    // SetGraphicsRootDescriptorTable and hold CBVs -- nothing else matters here.
    if (desc.Type != D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV ||
        (desc.Flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) == 0) {
        return;
    }
    const HeapInfo info{heap->GetCPUDescriptorHandleForHeapStart(),
                        heap->GetGPUDescriptorHandleForHeapStart(), increment,
                        desc.NumDescriptors};

    static std::atomic<int> logged{0};
    const int count = fmvr::log::CountCall(logged);
    if (count < 4) {
        GVR_INFO("CreateDescriptorHeap() #%d: CBV_SRV_UAV shader-visible, "
                 "count=%u increment=%u gpuStart=0x%llx",
                 count, desc.NumDescriptors, increment,
                 static_cast<unsigned long long>(info.gpuStart.ptr));
    }

    std::lock_guard<std::mutex> lock(g_diagMutex);
    if (g_heapsByCpuStart.size() >= kMaxHeaps) {
        return;
    }
    g_heapsByCpuStart[info.cpuStart.ptr] = info;
    g_heapsByGpuStart[info.gpuStart.ptr] = info;
}

void TrackConstantBufferView(const D3D12_CONSTANT_BUFFER_VIEW_DESC* desc,
                             D3D12_CPU_DESCRIPTOR_HANDLE destDescriptor) {
    if (desc == nullptr) {
        return;  // Null CBV desc just clears the slot.
    }

    std::lock_guard<std::mutex> lock(g_diagMutex);
    if (g_cbvByGpuPtr.size() >= kMaxCbvEntries) {
        return;
    }

    HeapInfo heap{};
    if (!FindHeap(g_heapsByCpuStart, destDescriptor.ptr, &heap)) {
        return;  // Written into a non-shader-visible (staging) heap; nothing
                 // will ever bind straight to it.
    }
    const UINT64 index = (destDescriptor.ptr - heap.cpuStart.ptr) / heap.increment;
    const UINT64 gpuEquivalentPtr =
        heap.gpuStart.ptr + index * static_cast<UINT64>(heap.increment);
    g_cbvByGpuPtr[gpuEquivalentPtr] = CbvEntry{desc->BufferLocation, desc->SizeInBytes};
}

// Mirrors TrackConstantBufferView. `resource` is required here (unlike a
// CBV desc, an SRV desc has no BufferLocation of its own -- the GVA has to
// come from the resource itself), and only buffer-dimension views on a
// resource with a real GPU virtual address are worth tracking; a texture SRV
// can never be the camera cbuffer.
void TrackShaderResourceView(ID3D12Resource* resource,
                             const D3D12_SHADER_RESOURCE_VIEW_DESC* desc,
                             D3D12_CPU_DESCRIPTOR_HANDLE destDescriptor) {
    if (resource == nullptr) {
        return;  // Null-resource SRVs are valid (tier-3 bindless "hole"
                 // descriptors) but never a buffer.
    }
    // A null desc means "use the resource's natural format/dimension" --
    // only meaningful for textures in practice, never a structured buffer,
    // so nothing to track.
    if (desc == nullptr || desc->ViewDimension != D3D12_SRV_DIMENSION_BUFFER) {
        return;
    }

    const D3D12_GPU_VIRTUAL_ADDRESS gva = resource->GetGPUVirtualAddress();
    if (gva == 0) {
        return;
    }

    const UINT stride = desc->Buffer.StructureByteStride;
    // Raw/typed buffer views (StructureByteStride == 0) address by element
    // count against the DXGI format's size, but structured-buffer camera
    // data is the interesting case and always carries a real stride; treat
    // an unstrided view's element size as 4 bytes (matches R32_* formats,
    // the common raw-buffer case) purely so byteOffset/byteSize stay
    // approximately right rather than silently zero.
    const UINT elementSize = stride != 0 ? stride : 4;

    std::lock_guard<std::mutex> lock(g_diagMutex);
    if (g_srvByGpuPtr.size() >= kMaxSrvEntries) {
        return;
    }

    HeapInfo heap{};
    if (!FindHeap(g_heapsByCpuStart, destDescriptor.ptr, &heap)) {
        return;  // Non-shader-visible (staging) heap -- nothing will bind to it.
    }
    const UINT64 index = (destDescriptor.ptr - heap.cpuStart.ptr) / heap.increment;
    const UINT64 gpuEquivalentPtr =
        heap.gpuStart.ptr + index * static_cast<UINT64>(heap.increment);

    g_srvByGpuPtr[gpuEquivalentPtr] =
        SrvEntry{gva, static_cast<UINT64>(desc->Buffer.FirstElement) * elementSize,
                static_cast<UINT64>(desc->Buffer.NumElements) * elementSize, stride};
}

void MaybeDumpFromDescriptorTable(const char* pipeline, UINT rootParameterIndex,
                                  void* pso, D3D12_GPU_DESCRIPTOR_HANDLE baseDescriptor) {
    // Round 15: graphics root=2 / compute root=0/1 -- the three roots the
    // override test targets -- are resolved entirely through *this* path
    // (descriptor table -> CBV/SRV lookup), never through a direct root CBV.
    // The override test was originally wired only into MaybeDumpConstantBuffer
    // (the direct-root-CBV path), so it silently never saw any of this
    // traffic -- confirmed via a temporary unconditional log that caught
    // hundreds of root=2/compute binds in the same window the override's own
    // counters stayed at zero. Checked lock-free, same reasoning as
    // MaybeDumpConstantBuffer's own copy of this check.
    bool attemptOverride = ShouldAttemptOverrideForTest(pipeline, rootParameterIndex);

    std::lock_guard<std::mutex> lock(g_diagMutex);
    const DumpKey key = DedupeKey(pipeline[0] == 'c', rootParameterIndex, pso);
    // Deliberately not gated behind ShouldAttemptDump like the read-only dump
    // below -- the override needs to keep firing regardless of the
    // diagnostic budget/redump state, same as MaybeDumpConstantBuffer's copy.
    bool attemptDump = ShouldAttemptDump(key);
    if (!attemptOverride && !attemptDump) {
        return;
    }

    HeapInfo heap{};
    if (!FindHeap(g_heapsByGpuStart, baseDescriptor.ptr, &heap)) {
        return;
    }

    const UINT64 baseIndex = (baseDescriptor.ptr - heap.gpuStart.ptr) / heap.increment;
    const UINT64 slotsLeftInHeap = heap.count - baseIndex;
    const UINT64 scanSlots =
        slotsLeftInHeap < kMaxTableScanSlots ? slotsLeftInHeap : kMaxTableScanSlots;

    for (UINT64 slot = 0; slot < scanSlots; ++slot) {
        const UINT64 candidatePtr =
            baseDescriptor.ptr + slot * static_cast<UINT64>(heap.increment);

        D3D12_GPU_VIRTUAL_ADDRESS gva = 0;
        const auto cbvIt = g_cbvByGpuPtr.find(candidatePtr);
        if (cbvIt != g_cbvByGpuPtr.end()) {
            gva = cbvIt->second.gva;
        } else {
            const auto srvIt = g_srvByGpuPtr.find(candidatePtr);
            if (srvIt != g_srvByGpuPtr.end()) {
                GVR_INFO(
                    "descriptor table slot %llu resolved to a buffer SRV "
                    "(stride=%u) -- trying it as a camera-cbuffer candidate too",
                    static_cast<unsigned long long>(slot), srvIt->second.elementStride);
                gva = srvIt->second.gva + srvIt->second.byteOffset;
            } else {
                continue;
            }
        }

        if (attemptOverride &&
            ApplyOverrideOrientationForTest(pipeline, rootParameterIndex, gva)) {
            // Act on the first matching slot only, then stop -- same
            // single-action-per-call shape as the dump path below. Applying
            // to every slot in every bind (32 slots x hundreds of binds x
            // 60fps) is what made the first cut of this test drop the game
            // to a stutter; one write per bind is plenty to corrupt the
            // buffer visibly, and one object per key-press is what actually
            // isolates which object this data drives.
            attemptOverride = false;
        }
        if (attemptDump && TryDumpGva(pipeline, rootParameterIndex, pso, gva)) {
            attemptDump = false;  // Matches the original single-dump-per-call behavior.
        }
        if (!attemptOverride && !attemptDump) {
            return;
        }
    }
}

// Forward declaration -- defined in the "Probe helpers" section below, but
// CreateSwapChainDetour (declared before it, so it can be installed at probe
// time) needs to call it.
void EnsureDeviceHooksInstalled(ID3D12Device* device);

// ---------------------------------------------------------------------------
// Detours.
// ---------------------------------------------------------------------------

HRESULT STDMETHODCALLTYPE MapDetour(ID3D12Resource* resource, UINT subresource,
                                    const D3D12_RANGE* readRange, void** data) {
    const auto original = g_mapHook.Original<PFN_Map>();
    const HRESULT hr = original(resource, subresource, readRange, data);
    if (SUCCEEDED(hr) && data != nullptr && *data != nullptr &&
        g_diagnosticsActive.load(std::memory_order_relaxed)) {
        TrackResource(resource, *data);
    }
    return hr;
}

void STDMETHODCALLTYPE SetGraphicsRootConstantBufferViewDetour(
    ID3D12GraphicsCommandList* list, UINT rootParameterIndex,
    D3D12_GPU_VIRTUAL_ADDRESS bufferLocation) {
    const auto original =
        g_setCbvHook.Original<PFN_SetGraphicsRootConstantBufferView>();
    original(list, rootParameterIndex, bufferLocation);

    if (g_diagnosticsActive.load(std::memory_order_relaxed)) {
        MaybeDumpConstantBuffer("graphics", rootParameterIndex, GetCurrentPso(list),
                                bufferLocation);
    }
}

void STDMETHODCALLTYPE SetComputeRootConstantBufferViewDetour(
    ID3D12GraphicsCommandList* list, UINT rootParameterIndex,
    D3D12_GPU_VIRTUAL_ADDRESS bufferLocation) {
    const auto original =
        g_setComputeCbvHook.Original<PFN_SetGraphicsRootConstantBufferView>();
    original(list, rootParameterIndex, bufferLocation);

    if (g_diagnosticsActive.load(std::memory_order_relaxed)) {
        MaybeDumpConstantBuffer("compute", rootParameterIndex, GetCurrentPso(list),
                                bufferLocation);
    }
}

void STDMETHODCALLTYPE SetGraphicsRootDescriptorTableDetour(
    ID3D12GraphicsCommandList* list, UINT rootParameterIndex,
    D3D12_GPU_DESCRIPTOR_HANDLE baseDescriptor) {
    const auto original =
        g_setDescTableHook.Original<PFN_SetGraphicsRootDescriptorTable>();

    static std::atomic<int> logged{0};
    const int count = fmvr::log::CountCall(logged);
    if (count < 8) {
        GVR_INFO("SetGraphicsRootDescriptorTable() #%d: root=%u handle=0x%llx",
                 count, rootParameterIndex,
                 static_cast<unsigned long long>(baseDescriptor.ptr));
    }

    original(list, rootParameterIndex, baseDescriptor);

    if (g_diagnosticsActive.load(std::memory_order_relaxed)) {
        MaybeDumpFromDescriptorTable("graphics", rootParameterIndex, GetCurrentPso(list),
                                     baseDescriptor);
    }
}

void STDMETHODCALLTYPE SetComputeRootDescriptorTableDetour(
    ID3D12GraphicsCommandList* list, UINT rootParameterIndex,
    D3D12_GPU_DESCRIPTOR_HANDLE baseDescriptor) {
    const auto original =
        g_setComputeDescTableHook.Original<PFN_SetGraphicsRootDescriptorTable>();

    static std::atomic<int> logged{0};
    const int count = fmvr::log::CountCall(logged);
    if (count < 8) {
        GVR_INFO("SetComputeRootDescriptorTable() #%d: root=%u handle=0x%llx",
                 count, rootParameterIndex,
                 static_cast<unsigned long long>(baseDescriptor.ptr));
    }

    original(list, rootParameterIndex, baseDescriptor);

    if (g_diagnosticsActive.load(std::memory_order_relaxed)) {
        MaybeDumpFromDescriptorTable("compute", rootParameterIndex, GetCurrentPso(list),
                                     baseDescriptor);
    }
}

void STDMETHODCALLTYPE SetPipelineStateDetour(ID3D12GraphicsCommandList* list,
                                              ID3D12PipelineState* pso) {
    const auto original = g_setPipelineStateHook.Original<PFN_SetPipelineState>();
    original(list, pso);
    ShaderHunterOnSetPipelineState(list, pso);

    if (!g_diagnosticsActive.load(std::memory_order_relaxed)) {
        return;
    }

    static std::atomic<int> logged{0};
    const int count = fmvr::log::CountCall(logged);
    if (count < 8) {
        GVR_INFO("SetPipelineState() #%d: list=%p pso=%p", count, list, pso);
    }

    std::lock_guard<std::mutex> lock(g_diagMutex);
    g_currentPso[list] = pso;
}

HRESULT STDMETHODCALLTYPE ResetDetour(ID3D12GraphicsCommandList* list,
                                      ID3D12CommandAllocator* allocator,
                                      ID3D12PipelineState* initialState) {
    const auto original = g_resetHook.Original<PFN_Reset>();
    const HRESULT hr = original(list, allocator, initialState);

    // Session 2, round 9 ran the write test from here (see kResetIndex's
    // comment) -- proved a partial effect (billboard nameplates reacted)
    // but not the main view, diagnosed as still too late: the view/
    // projection bake happens earlier in the same CPU tick that writes the
    // struct. Round 10 superseded this with an inline hook at the write
    // instruction itself (dx12_camera_write_hook.cpp), which lands
    // mem::OnCameraStructWritten before that bake instead of guessing at an
    // earlier vtable call to hook. Left installed as a passthrough -- no
    // write-test responsibility left here.

    return hr;
}

// Session-1 next-step #1: these carry a raw 32-bit value straight from the
// game's own code (not resolved against any tracked resource, unlike the CBV
// hooks above) -- purely observational, to see whether one settles into a
// small-integer, monotonically-changing pattern consistent with a bindless
// heap index. Logged unconditionally for the first N calls per
// (pipeline, isArray) bucket; correlating a specific root index against the
// SRV table dumps above is manual, eyeballed-from-the-log work for now.
void STDMETHODCALLTYPE SetGraphicsRoot32BitConstantDetour(
    ID3D12GraphicsCommandList* list, UINT rootParameterIndex, UINT srcData,
    UINT destOffsetIn32BitValues) {
    const auto original =
        g_setRoot32BitConstantHook.Original<PFN_SetRoot32BitConstant>();

    static std::atomic<int> logged{0};
    const int count = fmvr::log::CountCall(logged);
    if (count < 24) {
        GVR_INFO("SetGraphicsRoot32BitConstant() #%d: root=%u value=%u (0x%x) destOffset=%u",
                 count, rootParameterIndex, srcData, srcData, destOffsetIn32BitValues);
    }

    original(list, rootParameterIndex, srcData, destOffsetIn32BitValues);
}

void STDMETHODCALLTYPE SetComputeRoot32BitConstantDetour(
    ID3D12GraphicsCommandList* list, UINT rootParameterIndex, UINT srcData,
    UINT destOffsetIn32BitValues) {
    const auto original =
        g_setComputeRoot32BitConstantHook.Original<PFN_SetRoot32BitConstant>();

    static std::atomic<int> logged{0};
    const int count = fmvr::log::CountCall(logged);
    if (count < 24) {
        GVR_INFO("SetComputeRoot32BitConstant() #%d: root=%u value=%u (0x%x) destOffset=%u",
                 count, rootParameterIndex, srcData, srcData, destOffsetIn32BitValues);
    }

    original(list, rootParameterIndex, srcData, destOffsetIn32BitValues);
}

void STDMETHODCALLTYPE SetGraphicsRoot32BitConstantsDetour(
    ID3D12GraphicsCommandList* list, UINT rootParameterIndex,
    UINT num32BitValuesToSet, const void* srcData, UINT destOffsetIn32BitValues) {
    const auto original =
        g_setRoot32BitConstantsHook.Original<PFN_SetRoot32BitConstants>();

    static std::atomic<int> logged{0};
    const int count = fmvr::log::CountCall(logged);
    if (count < 24 && srcData != nullptr) {
        const uint32_t* values = reinterpret_cast<const uint32_t*>(srcData);
        const UINT toPrint = num32BitValuesToSet < 4 ? num32BitValuesToSet : 4;
        char buf[128] = {};
        int written = 0;
        for (UINT i = 0; i < toPrint && written < static_cast<int>(sizeof(buf)) - 16; ++i) {
            written += _snprintf_s(buf + written, sizeof(buf) - written, _TRUNCATE,
                                   "%u ", values[i]);
        }
        GVR_INFO(
            "SetGraphicsRoot32BitConstants() #%d: root=%u count=%u "
            "destOffset=%u values=[%s%s]",
            count, rootParameterIndex, num32BitValuesToSet, destOffsetIn32BitValues,
            buf, num32BitValuesToSet > toPrint ? "..." : "");
    }

    original(list, rootParameterIndex, num32BitValuesToSet, srcData,
             destOffsetIn32BitValues);
}

void STDMETHODCALLTYPE SetComputeRoot32BitConstantsDetour(
    ID3D12GraphicsCommandList* list, UINT rootParameterIndex,
    UINT num32BitValuesToSet, const void* srcData, UINT destOffsetIn32BitValues) {
    const auto original =
        g_setComputeRoot32BitConstantsHook.Original<PFN_SetRoot32BitConstants>();

    static std::atomic<int> logged{0};
    const int count = fmvr::log::CountCall(logged);
    if (count < 24 && srcData != nullptr) {
        const uint32_t* values = reinterpret_cast<const uint32_t*>(srcData);
        const UINT toPrint = num32BitValuesToSet < 4 ? num32BitValuesToSet : 4;
        char buf[128] = {};
        int written = 0;
        for (UINT i = 0; i < toPrint && written < static_cast<int>(sizeof(buf)) - 16; ++i) {
            written += _snprintf_s(buf + written, sizeof(buf) - written, _TRUNCATE,
                                   "%u ", values[i]);
        }
        GVR_INFO(
            "SetComputeRoot32BitConstants() #%d: root=%u count=%u "
            "destOffset=%u values=[%s%s]",
            count, rootParameterIndex, num32BitValuesToSet, destOffsetIn32BitValues,
            buf, num32BitValuesToSet > toPrint ? "..." : "");
    }

    original(list, rootParameterIndex, num32BitValuesToSet, srcData,
             destOffsetIn32BitValues);
}

HRESULT STDMETHODCALLTYPE CreateDescriptorHeapDetour(
    ID3D12Device* device, const D3D12_DESCRIPTOR_HEAP_DESC* desc, REFIID riid,
    void** ppvHeap) {
    const auto original = g_createDescriptorHeapHook.Original<PFN_CreateDescriptorHeap>();
    const HRESULT hr = original(device, desc, riid, ppvHeap);
    if (SUCCEEDED(hr) && desc != nullptr && ppvHeap != nullptr && *ppvHeap != nullptr &&
        g_diagnosticsActive.load(std::memory_order_relaxed)) {
        // ppvHeap satisfies whatever riid was requested; every real caller
        // requests ID3D12DescriptorHeap (or a newer version with the same
        // vtable prefix), so this cast is safe in practice.
        auto* heap = reinterpret_cast<ID3D12DescriptorHeap*>(*ppvHeap);
        const UINT increment = device->GetDescriptorHandleIncrementSize(desc->Type);
        TrackDescriptorHeap(heap, *desc, increment);
    }
    return hr;
}

void STDMETHODCALLTYPE CreateConstantBufferViewDetour(
    ID3D12Device* device, const D3D12_CONSTANT_BUFFER_VIEW_DESC* desc,
    D3D12_CPU_DESCRIPTOR_HANDLE destDescriptor) {
    const auto original =
        g_createCbvHook.Original<PFN_CreateConstantBufferView>();
    original(device, desc, destDescriptor);
    if (g_diagnosticsActive.load(std::memory_order_relaxed)) {
        TrackConstantBufferView(desc, destDescriptor);
    }
}

void STDMETHODCALLTYPE CreateShaderResourceViewDetour(
    ID3D12Device* device, ID3D12Resource* resource,
    const D3D12_SHADER_RESOURCE_VIEW_DESC* desc,
    D3D12_CPU_DESCRIPTOR_HANDLE destDescriptor) {
    const auto original =
        g_createSrvHook.Original<PFN_CreateShaderResourceView>();
    original(device, resource, desc, destDescriptor);

    if (!g_diagnosticsActive.load(std::memory_order_relaxed)) {
        return;
    }

    // Only log/track buffer-dimension views -- the overwhelming majority of
    // SRVs are textures (shadow maps, GBuffer, etc.), which can never be the
    // camera cbuffer and would drown the log if logged unconditionally.
    if (desc != nullptr && desc->ViewDimension == D3D12_SRV_DIMENSION_BUFFER) {
        static std::atomic<int> logged{0};
        const int count = fmvr::log::CountCall(logged);
        if (count < 16) {
            GVR_INFO(
                "CreateShaderResourceView() buffer #%d: resource=%p "
                "firstElement=%llu numElements=%u stride=%u fmt=%d "
                "gva=0x%llx",
                count, resource,
                static_cast<unsigned long long>(desc->Buffer.FirstElement),
                desc->Buffer.NumElements, desc->Buffer.StructureByteStride,
                static_cast<int>(desc->Format),
                resource != nullptr
                    ? static_cast<unsigned long long>(resource->GetGPUVirtualAddress())
                    : 0ull);
        }
        TrackShaderResourceView(resource, desc, destDescriptor);
    }
}

// The queue the game presents with; the overlay draws on it.
ID3D12CommandQueue* g_gameQueue = nullptr;
VTableHook g_afwExecuteHook;
using PFN_ExecuteCommandLists =
    void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);

void STDMETHODCALLTYPE AfwExecuteDetour(ID3D12CommandQueue* queue, UINT count,
                                        ID3D12CommandList* const* lists) {
    g_afwExecuteHook.Original<PFN_ExecuteCommandLists>()(queue, count, lists);
    xr12::AfwCommandListsSubmitted(queue, count, lists);
}

// Diagnostic watchdog: when Present stops for 4 s, logs where the thread that
// last presented is (module + offset per frame), once per stall.
std::atomic<DWORD> g_presentThread{0};
std::atomic<ULONGLONG> g_lastPresent{0};
std::atomic<int> g_presentStage{0};

void LogThreadStack(DWORD threadId) {
    HANDLE thread = ::OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION,
                                 FALSE, threadId);
    if (thread == nullptr) return;
    if (::SuspendThread(thread) == static_cast<DWORD>(-1)) {
        ::CloseHandle(thread);
        return;
    }
    CONTEXT context{};
    context.ContextFlags = CONTEXT_FULL;
    if (::GetThreadContext(thread, &context)) {
        for (int frame = 0; frame < 32 && context.Rip != 0; ++frame) {
            HMODULE module = nullptr;
            char name[MAX_PATH] = "?";
            if (::GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                         GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                     reinterpret_cast<LPCSTR>(context.Rip), &module)) {
                ::GetModuleFileNameA(module, name, MAX_PATH);
            }
            GVR_INFO("watchdog:   #%02d %s+0x%llX", frame, name,
                     module ? context.Rip - reinterpret_cast<DWORD64>(module) : context.Rip);
            DWORD64 imageBase = 0;
            PRUNTIME_FUNCTION function = ::RtlLookupFunctionEntry(context.Rip, &imageBase, nullptr);
            if (function == nullptr) {
                context.Rip = *reinterpret_cast<DWORD64*>(context.Rsp);
                context.Rsp += 8;
            } else {
                void* handlerData = nullptr;
                DWORD64 establisher = 0;
                ::RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, context.Rip, function, &context,
                                   &handlerData, &establisher, nullptr);
            }
        }
    }
    ::ResumeThread(thread);
    ::CloseHandle(thread);
}

// The window the game presents to.
std::atomic<HWND> g_presentWindow{nullptr};

// The refresh rate of the monitor the game's window is on, when it changes.
// Our own import of EnumDisplaySettings is not spoofed (only the game's is).
void LogMonitorRefresh() {
    const HWND window = g_presentWindow.load();
    if (window == nullptr) return;
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (!::GetMonitorInfoW(::MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &info) ||
        !::EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode)) {
        return;
    }
    // The real window: only the game's own GetWindowRect import is spoofed.
    RECT rect{};
    static RECT lastRect{};
    if (::GetWindowRect(window, &rect) && !::EqualRect(&rect, &lastRect)) {
        lastRect = rect;
        GVR_INFO("monitor: window now at %ld,%ld, %ldx%ld, in front %d", rect.left, rect.top,
                 rect.right - rect.left, rect.bottom - rect.top,
                 ::GetForegroundWindow() == window ? 1 : 0);
    }
    static DEVMODEW last{};
    static std::wstring lastDevice;
    if (lastDevice == info.szDevice && last.dmDisplayFrequency == mode.dmDisplayFrequency &&
        last.dmPelsWidth == mode.dmPelsWidth && last.dmPelsHeight == mode.dmPelsHeight) {
        return;
    }
    last = mode;
    lastDevice = info.szDevice;
    GVR_INFO("monitor: the game's window is on %ls, %lux%lu at %lu Hz", info.szDevice,
             mode.dmPelsWidth, mode.dmPelsHeight, mode.dmDisplayFrequency);
}

DWORD WINAPI PresentWatchdog(void*) {
    bool reported = false;
    for (;;) {
        ::Sleep(1000);
        forza::FindFrameLimiter();
        if (vr12::GetSettings().logEnabled.load()) {
            LogMonitorRefresh();
            vr12::PollGameConfig();
        }
        const ULONGLONG last = g_lastPresent.load();
        if (last == 0) continue;
        const bool stalled = ::GetTickCount64() - last > 4000;
        if (stalled && !reported) {
            reported = true;
            GVR_WARN("watchdog: no Present for 4 s (mod stage %d); thread %lu is at:",
                     g_presentStage.load(), g_presentThread.load());
            LogThreadStack(g_presentThread.load());
            // And the thread that owns the game's window (DXGI's Present can
            // wait on it).
            struct Find {
                static BOOL CALLBACK Each(HWND window, LPARAM out) {
                    DWORD pid = 0;
                    const DWORD tid = ::GetWindowThreadProcessId(window, &pid);
                    if (pid == ::GetCurrentProcessId() && ::IsWindowVisible(window)) {
                        *reinterpret_cast<DWORD*>(out) = tid;
                        return FALSE;
                    }
                    return TRUE;
                }
            };
            DWORD windowThread = 0;
            ::EnumWindows(&Find::Each, reinterpret_cast<LPARAM>(&windowThread));
            if (windowThread != 0 && windowThread != g_presentThread.load()) {
                GVR_WARN("watchdog: window thread %lu is at:", windowThread);
                LogThreadStack(windowThread);
            }
        }
        if (!stalled) reported = false;
    }
}

// The mod's per-frame work, before the game's frame goes to the screen.
// Returns the sync interval to present with.
UINT BeforePresent(IDXGISwapChain* swapChain, UINT syncInterval, UINT flags) {
    // Guard against one present entry point reaching the other inside DXGI.
    thread_local bool inside = false;
    if (inside) return syncInterval;
    struct Scope {
        Scope() { inside = true; }
        ~Scope() { inside = false; }
    } scope;
    g_frameCounter.fetch_add(1, std::memory_order_relaxed);
    g_presentThread.store(::GetCurrentThreadId());
    g_lastPresent.store(::GetTickCount64());
    DXGI_SWAP_CHAIN_DESC desc{};
    if (SUCCEEDED(swapChain->GetDesc(&desc))) g_presentWindow.store(desc.OutputWindow);
    {
        static std::once_flag once;
        std::call_once(once, [] {
            if (HANDLE t = ::CreateThread(nullptr, 0, &PresentWatchdog, nullptr, 0, nullptr))
                ::CloseHandle(t);
        });
    }

    // Developer test keys for the camera path (Debug tab).
    mem::PollCameraTransformTestKey();
    forza::Tick();
    forza::SkipFrameLimit();
    dev::PollHuntCommand();

    HudSurveyOnPresent(swapChain);
    ShaderHunterOnPresent();

    // Everything the mod itself draws from here on is exempt from hiding.
    const ShaderHunterExempt exempt;

    guides::Poll();

    // The settings overlay goes into the backbuffer first, so the headset's
    // copy of the frame includes it.
    g_presentStage.store(1);
    ui12::RenderOverlay(swapChain, g_gameQueue);
    g_presentStage.store(2);

    // Hands this frame to the headset and fetches the head pose for the
    // next one; blocks until the runtime wants another frame.
    xr12::OnPresent(swapChain);
    xr12::SealAfwFrame();
    g_presentStage.store(3);

    // If the overlay went to its own panel in the headset, put it on the
    // monitor's picture as well.
    ui12::RenderOverlayForMonitor(swapChain, g_gameQueue);

    static std::atomic<int> logged{0};
    const int count = fmvr::log::CountCall(logged);
    if (count < 3) {
        GVR_INFO("Present #%d (sync=%u flags=0x%x)", count, syncInterval, flags);
    }

    // With the headset running, xrWaitFrame (inside xr12::OnPresent) already
    // paces the game to the headset. Waiting for the monitor's vsync as well
    // makes two clocks fight: frames arrive in an uneven rhythm that beats
    // about once a second (GridLegendsVR, plan-legends.md round 26).
    return xr12::GetStats().sessionRunning ? 0u : syncInterval;
}

// Runs the real Present and reports how long it blocked.
template <typename Call>
HRESULT TimedPresent(UINT syncInterval, Call&& call) {
    LARGE_INTEGER frequency, before, after;
    ::QueryPerformanceFrequency(&frequency);
    ::QueryPerformanceCounter(&before);
    const HRESULT result = call();
    ::QueryPerformanceCounter(&after);
    xr12::OnPresented((after.QuadPart - before.QuadPart) * 1000.0 / frequency.QuadPart,
                      syncInterval);
    return result;
}

// The flags to present with; logs how the game presents, when it changes.
// With its frame rate unlocked the game asks for sync 0 with
// DXGI_PRESENT_ALLOW_TEARING (0x200), with a frame-rate target sync 0 without
// it, and then a 60 Hz desktop holds the GPU queue to 60 (measured
// 2026-12-22). The flag is only valid windowed, without vsync, on a swapchain
// made for it.
UINT PresentFlags(IDXGISwapChain* swapChain, UINT gameSync, UINT sync, UINT flags) {
    UINT used = flags;
    DXGI_SWAP_CHAIN_DESC desc{};
    if (vr12::GetSettings().presentTearing.load() && sync == 0 &&
        xr12::GetStats().sessionRunning && SUCCEEDED(swapChain->GetDesc(&desc)) &&
        desc.Windowed && (desc.Flags & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING) != 0) {
        used |= DXGI_PRESENT_ALLOW_TEARING;
    }
    static std::atomic<uint64_t> last{UINT64_MAX};
    const uint64_t now = static_cast<uint64_t>(gameSync & 0xF) << 48 |
                         static_cast<uint64_t>(sync & 0xF) << 40 |
                         static_cast<uint64_t>(flags & 0xFFFF) << 16 | (used & 0xFFFF);
    if (last.exchange(now) != now) {
        GVR_INFO("Present: the game asks sync %u flags 0x%x; used sync %u flags 0x%x", gameSync,
                 flags, sync, used);
    }
    return used;
}

HRESULT STDMETHODCALLTYPE PresentDetour(IDXGISwapChain* swapChain, UINT syncInterval,
                                        UINT flags) {
    const auto original = g_presentHook.Original<PFN_Present>();
    if (flags & DXGI_PRESENT_TEST) return original(swapChain, syncInterval, flags);
    const UINT gameSync = syncInterval;
    syncInterval = BeforePresent(swapChain, syncInterval, flags);
    flags = PresentFlags(swapChain, gameSync, syncInterval, flags);
    if (vr12::GetSettings().logEnabled.load()) frameprobe::MarkFrame(g_gameQueue);
    return TimedPresent(syncInterval, [&] { return original(swapChain, syncInterval, flags); });
}

// Forza's earlier VR attempt saw both Present and Present1 in use
// (D:\_vrsrc\ForzaMotorsportVR, render_hook.cpp); either reaches the mod.
HRESULT STDMETHODCALLTYPE Present1Detour(IDXGISwapChain1* swapChain, UINT syncInterval,
                                         UINT flags, const DXGI_PRESENT_PARAMETERS* params) {
    const auto original = g_present1Hook.Original<PFN_Present1>();
    if (flags & DXGI_PRESENT_TEST) return original(swapChain, syncInterval, flags, params);
    const UINT gameSync = syncInterval;
    syncInterval = BeforePresent(swapChain, syncInterval, flags);
    flags = PresentFlags(swapChain, gameSync, syncInterval, flags);
    if (vr12::GetSettings().logEnabled.load()) frameprobe::MarkFrame(g_gameQueue);
    return TimedPresent(syncInterval,
                        [&] { return original(swapChain, syncInterval, flags, params); });
}

// IDXGISwapChain::ResizeBuffers (13) and IDXGISwapChain3::ResizeBuffers1
// (39). In windowed mode Forza resizes its swapchain to its window, and on a
// single wide monitor it keeps fitting its window to the monitor; the render
// size for the headset is substituted here so the game renders at it
// whatever its window is (docs/DECISIONS.md 13).
constexpr size_t kResizeBuffersIndex = 13;
constexpr size_t kResizeBuffers1Index = 39;
using PFN_ResizeBuffers = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT,
                                                      DXGI_FORMAT, UINT);
using PFN_ResizeBuffers1 = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain3*, UINT, UINT, UINT,
                                                       DXGI_FORMAT, UINT, const UINT*,
                                                       IUnknown* const*);

void SubstituteRenderSize(IDXGISwapChain* swapChain, UINT* width, UINT* height,
                          const char* via) {
    static std::atomic<int> logged{0};
    DXGI_SWAP_CHAIN_DESC desc{};
    unsigned wantWidth = 0;
    unsigned wantHeight = 0;
    int virtualWidth = 0;
    int virtualHeight = 0;
    if (VirtualClientSize(&virtualWidth, &virtualHeight)) {
        wantWidth = static_cast<unsigned>(virtualWidth);
        wantHeight = static_cast<unsigned>(virtualHeight);
    }
    const bool substitute = SUCCEEDED(swapChain->GetDesc(&desc)) && desc.Windowed &&
                            (wantWidth != 0 || ui12::WantedRenderSize(&wantWidth, &wantHeight));
    if (fmvr::log::CountCall(logged) < 40) {
        GVR_INFO("%s(%u x %u)%s", via, *width, *height,
                 substitute ? " -> render size for the headset" : "");
    }
    if (substitute) {
        *width = wantWidth;
        *height = wantHeight;
    }
}

HRESULT STDMETHODCALLTYPE ResizeBuffersDetour(IDXGISwapChain* swapChain, UINT count, UINT width,
                                              UINT height, DXGI_FORMAT format, UINT flags) {
    SubstituteRenderSize(swapChain, &width, &height, "IDXGISwapChain::ResizeBuffers");
    return g_resizeBuffersHook.Original<PFN_ResizeBuffers>()(swapChain, count, width, height,
                                                             format, flags);
}

HRESULT STDMETHODCALLTYPE ResizeBuffers1Detour(IDXGISwapChain3* swapChain, UINT count,
                                               UINT width, UINT height, DXGI_FORMAT format,
                                               UINT flags, const UINT* nodeMasks,
                                               IUnknown* const* queues) {
    SubstituteRenderSize(swapChain, &width, &height, "IDXGISwapChain3::ResizeBuffers1");
    return g_resizeBuffers1Hook.Original<PFN_ResizeBuffers1>()(
        swapChain, count, width, height, format, flags, nodeMasks, queues);
}

void InstallPresentHookOnce(IDXGISwapChain* swapChain) {
    bool expected = false;
    if (!g_presentHooked.compare_exchange_strong(expected, true)) {
        return;
    }
    if (g_presentHook.Install(swapChain, kPresentIndex,
                              reinterpret_cast<void*>(&PresentDetour))) {
        GVR_INFO("hooked IDXGISwapChain::Present");
    }
    if (vr12::GetSettings().resizeHook.load() || WindowSpoofActive()) {
        g_resizeBuffersHook.Install(swapChain, kResizeBuffersIndex,
                                    reinterpret_cast<void*>(&ResizeBuffersDetour));
        IDXGISwapChain3* swapChain3 = nullptr;
        if (SUCCEEDED(swapChain->QueryInterface(IID_PPV_ARGS(&swapChain3)))) {
            g_resizeBuffers1Hook.Install(swapChain3, kResizeBuffers1Index,
                                         reinterpret_cast<void*>(&ResizeBuffers1Detour));
            swapChain3->Release();
        }
    }
    IDXGISwapChain1* swapChain1 = nullptr;
    if (SUCCEEDED(swapChain->QueryInterface(IID_PPV_ARGS(&swapChain1)))) {
        if (g_present1Hook.Install(swapChain1, kPresent1Index,
                                   reinterpret_cast<void*>(&Present1Detour))) {
            GVR_INFO("hooked IDXGISwapChain1::Present1");
        }
        swapChain1->Release();
    }
}

// The game's swapchain has just been created on `pDevice` (for D3D12, the
// command queue it presents with). Forza Motorsport uses
// IDXGIFactory2::CreateSwapChainForHwnd (ReShade's log in the game folder:
// flip-discard, 2 buffers, RGBA8); the legacy CreateSwapChain is handled the
// same way. Streamline wraps the swapchain it returns to the game, but these
// hooks sit on the real factory's vtable, so they see the native objects.
void OnSwapChainCreated(IUnknown* pDevice, IDXGISwapChain* swapChain, const char* via) {
    if (swapChain == nullptr) {
        return;
    }
    static std::atomic<int> logged{0};
    if (fmvr::log::CountCall(logged) < 4) {
        DXGI_SWAP_CHAIN_DESC desc{};
        swapChain->GetDesc(&desc);
        GVR_INFO("%s: %ux%u fmt=%d buffers=%u flags=0x%x usage=0x%x windowed=%d swapchain=%p",
                 via, desc.BufferDesc.Width, desc.BufferDesc.Height,
                 static_cast<int>(desc.BufferDesc.Format), desc.BufferCount, desc.Flags,
                 static_cast<unsigned>(desc.BufferUsage), desc.Windowed, swapChain);
    }

    ID3D12CommandQueue* queue = nullptr;
    if (pDevice == nullptr || FAILED(pDevice->QueryInterface(IID_PPV_ARGS(&queue)))) {
        GVR_WARN("%s: device argument is not an ID3D12CommandQueue; ignored", via);
        return;
    }
    if (queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT) {
        GVR_WARN("%s: queue is not a DIRECT queue; ignored", via);
        queue->Release();
        return;
    }
    static std::atomic<bool> started{false};
    bool expected = false;
    if (started.compare_exchange_strong(expected, true)) {
        ID3D12Device* realDevice = nullptr;
        if (SUCCEEDED(queue->GetDevice(IID_PPV_ARGS(&realDevice))) && realDevice != nullptr) {
            GVR_INFO("swapchain queue %p on device %p: the game's DIRECT queue", queue,
                     realDevice);
            EnsureDeviceHooksInstalled(realDevice);
            if (!g_afwExecuteHook.Install(queue, 10,
                                          reinterpret_cast<void*>(&AfwExecuteDetour))) {
                GVR_ERROR("AFW: queue submission observer unavailable; AFW cannot capture");
            }
            const vr12::Settings& settings = vr12::GetSettings();
            if (settings.startXr.load()) {
                xr12::StartHeadTracker(realDevice, queue);
            } else {
                GVR_WARN("start_xr = 0: no OpenXR session (bisection switch)");
            }
            queue->AddRef();
            g_gameQueue = queue;
            if (settings.frameDiagnostics.load()) {
                if (!InstallHudSurveyHooks(realDevice)) {
                    GVR_WARN("hud survey hooks not installed");
                }
                if (!InstallShaderHunterHooks(realDevice)) {
                    GVR_WARN("shader hunter hook not installed");
                }
            } else {
                GVR_WARN("frame_diagnostics = 0: HUD survey and shader hunter off");
            }
            realDevice->Release();
        } else {
            GVR_ERROR("queue->GetDevice() failed -- cannot install command-list hooks");
        }
    } else if (queue != g_gameQueue) {
        // The headset session is bound to the first queue; a swapchain made on
        // another queue later (a device re-creation) is not followed yet.
        GVR_WARN("%s: swapchain on a different queue %p (first was %p); not followed", via,
                 queue, g_gameQueue);
    }
    queue->Release();
    InstallPresentHookOnce(swapChain);
}

HRESULT STDMETHODCALLTYPE CreateSwapChainDetour(IDXGIFactory* factory,
                                                IUnknown* pDevice,
                                                DXGI_SWAP_CHAIN_DESC* desc,
                                                IDXGISwapChain** swapChain) {
    const auto original = g_createSwapChainHook.Original<PFN_CreateSwapChain>();
    int virtualWidth = 0;
    int virtualHeight = 0;
    if (desc != nullptr && desc->Windowed && VirtualClientSize(&virtualWidth, &virtualHeight)) {
        GVR_INFO("virtual window: swapchain %ux%u -> %dx%d", desc->BufferDesc.Width,
                 desc->BufferDesc.Height, virtualWidth, virtualHeight);
        desc->BufferDesc.Width = static_cast<UINT>(virtualWidth);
        desc->BufferDesc.Height = static_cast<UINT>(virtualHeight);
    }
    const HRESULT hr = original(factory, pDevice, desc, swapChain);
    if (SUCCEEDED(hr) && swapChain != nullptr) {
        OnSwapChainCreated(pDevice, *swapChain, "IDXGIFactory::CreateSwapChain");
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE CreateSwapChainForHwndDetour(
    IDXGIFactory2* factory, IUnknown* pDevice, HWND hwnd,
    const DXGI_SWAP_CHAIN_DESC1* desc,
    const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreenDesc,
    IDXGIOutput* restrictToOutput, IDXGISwapChain1** swapChain) {
    const auto original =
        g_createSwapChainForHwndHook.Original<PFN_CreateSwapChainForHwnd>();
    // Virtual window: the buffers are the render size, stretched into the
    // desktop-sized window.
    DXGI_SWAP_CHAIN_DESC1 virtualDesc{};
    int virtualWidth = 0;
    int virtualHeight = 0;
    const bool windowed = fullscreenDesc == nullptr || fullscreenDesc->Windowed;
    if (desc != nullptr && windowed && VirtualClientSize(&virtualWidth, &virtualHeight)) {
        virtualDesc = *desc;
        virtualDesc.Width = static_cast<UINT>(virtualWidth);
        virtualDesc.Height = static_cast<UINT>(virtualHeight);
        virtualDesc.Scaling = DXGI_SCALING_STRETCH;
        GVR_INFO("virtual window: swapchain %ux%u -> %dx%d (scaling %d -> stretch)", desc->Width,
                 desc->Height, virtualWidth, virtualHeight, static_cast<int>(desc->Scaling));
        desc = &virtualDesc;
    }
    const HRESULT hr = original(factory, pDevice, hwnd, desc, fullscreenDesc,
                                restrictToOutput, swapChain);
    if (SUCCEEDED(hr) && swapChain != nullptr) {
        OnSwapChainCreated(pDevice, *swapChain, "IDXGIFactory2::CreateSwapChainForHwnd");
    }
    return hr;
}

// ---------------------------------------------------------------------------
// Probe helpers. Mirrors src/hooks/swapchain_hook.cpp: create a throwaway
// object purely to reach its vtable, patch it, release the object. COM
// vtables are shared per implementation, so the patch lands on every future
// instance -- including the game's -- with no polling required.
//
// Command-list and resource hooks are installed from the game's *real*
// ID3D12Device (obtained from the queue CreateSwapChain hands us), not a
// separately-created throwaway device. The first cut of this probed with its
// own device (created with a null/default adapter), and the hooks silently
// never fired -- GRID Legends passes a non-null, explicitly-chosen adapter to
// D3D12CreateDevice (confirmed in the ReShade log), so a throwaway device on
// a different adapter can end up with a genuinely different concrete command
// list implementation and therefore a different vtable. Probing off the same
// device the game itself is using removes that whole class of mismatch.
// ---------------------------------------------------------------------------

bool InstallCommandListAndResourceHooks(ID3D12Device* device) {
    bool ok = true;

    // Command list probe -> SetGraphicsRootConstantBufferView.
    ID3D12CommandAllocator* allocator = nullptr;
    HRESULT hr = device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                IID_PPV_ARGS(&allocator));
    if (SUCCEEDED(hr) && allocator != nullptr) {
        ID3D12GraphicsCommandList* list = nullptr;
        hr = device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                       allocator, nullptr, IID_PPV_ARGS(&list));
        if (SUCCEEDED(hr) && list != nullptr) {
            ok = g_setCbvHook.Install(
                     list, kSetGraphicsRootConstantBufferViewIndex,
                     reinterpret_cast<void*>(&SetGraphicsRootConstantBufferViewDetour)) &&
                 ok;
            ok = g_setDescTableHook.Install(
                     list, kSetGraphicsRootDescriptorTableIndex,
                     reinterpret_cast<void*>(&SetGraphicsRootDescriptorTableDetour)) &&
                 ok;
            ok = g_setComputeCbvHook.Install(
                     list, kSetComputeRootConstantBufferViewIndex,
                     reinterpret_cast<void*>(&SetComputeRootConstantBufferViewDetour)) &&
                 ok;
            ok = g_setComputeDescTableHook.Install(
                     list, kSetComputeRootDescriptorTableIndex,
                     reinterpret_cast<void*>(&SetComputeRootDescriptorTableDetour)) &&
                 ok;
            ok = g_setRoot32BitConstantHook.Install(
                     list, kSetGraphicsRoot32BitConstantIndex,
                     reinterpret_cast<void*>(&SetGraphicsRoot32BitConstantDetour)) &&
                 ok;
            ok = g_setRoot32BitConstantsHook.Install(
                     list, kSetGraphicsRoot32BitConstantsIndex,
                     reinterpret_cast<void*>(&SetGraphicsRoot32BitConstantsDetour)) &&
                 ok;
            ok = g_setComputeRoot32BitConstantHook.Install(
                     list, kSetComputeRoot32BitConstantIndex,
                     reinterpret_cast<void*>(&SetComputeRoot32BitConstantDetour)) &&
                 ok;
            ok = g_setComputeRoot32BitConstantsHook.Install(
                     list, kSetComputeRoot32BitConstantsIndex,
                     reinterpret_cast<void*>(&SetComputeRoot32BitConstantsDetour)) &&
                 ok;
            ok = g_setPipelineStateHook.Install(
                     list, kSetPipelineStateIndex,
                     reinterpret_cast<void*>(&SetPipelineStateDetour)) &&
                 ok;
            ok = g_resetHook.Install(list, kResetIndex,
                                     reinterpret_cast<void*>(&ResetDetour)) &&
                 ok;
            list->Release();
        } else {
            GVR_ERROR("probe CreateCommandList failed: %s", log::FormatHresult(hr).c_str());
            ok = false;
        }
        allocator->Release();
    } else {
        GVR_ERROR("probe CreateCommandAllocator failed: %s", log::FormatHresult(hr).c_str());
        ok = false;
    }

    // Device hooks -> CreateDescriptorHeap / CreateConstantBufferView. No
    // probe object needed here: `device` is already a live real object, so
    // its vtable is hooked directly.
    ok = g_createDescriptorHeapHook.Install(
             device, kCreateDescriptorHeapIndex,
             reinterpret_cast<void*>(&CreateDescriptorHeapDetour)) &&
         ok;
    ok = g_createCbvHook.Install(
             device, kCreateConstantBufferViewIndex,
             reinterpret_cast<void*>(&CreateConstantBufferViewDetour)) &&
         ok;
    ok = g_createSrvHook.Install(
             device, kCreateShaderResourceViewIndex,
             reinterpret_cast<void*>(&CreateShaderResourceViewDetour)) &&
         ok;

    // Resource probe -> Map.
    D3D12_HEAP_PROPERTIES heapProps{};
    heapProps.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC resourceDesc{};
    resourceDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    resourceDesc.Width = 256;
    resourceDesc.Height = 1;
    resourceDesc.DepthOrArraySize = 1;
    resourceDesc.MipLevels = 1;
    resourceDesc.SampleDesc.Count = 1;
    resourceDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    ID3D12Resource* resource = nullptr;
    hr = device->CreateCommittedResource(
        &heapProps, D3D12_HEAP_FLAG_NONE, &resourceDesc,
        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&resource));
    if (SUCCEEDED(hr) && resource != nullptr) {
        ok = g_mapHook.Install(resource, kMapIndex,
                               reinterpret_cast<void*>(&MapDetour)) &&
             ok;
        resource->Release();
    } else {
        GVR_ERROR("probe CreateCommittedResource failed: %s", log::FormatHresult(hr).c_str());
        ok = false;
    }

    return ok;
}

std::once_flag g_deviceHooksOnce;

void EnsureDeviceHooksInstalled(ID3D12Device* device) {
    std::call_once(g_deviceHooksOnce, [device]() {
        if (InstallCommandListAndResourceHooks(device)) {
            GVR_INFO("command-list/resource hooks installed from the game's real device");
        } else {
            GVR_ERROR("command-list/resource hook installation failed against the real device");
        }
    });
}

bool ProbeFactoryHooks() {
    bool ok = true;

    IDXGIFactory* factory = nullptr;
    HRESULT hr = proxy::RealCreateDXGIFactory1(IID_PPV_ARGS(&factory));
    if (SUCCEEDED(hr) && factory != nullptr) {
        ok = g_createSwapChainHook.Install(
                 factory, kCreateSwapChainIndex,
                 reinterpret_cast<void*>(&CreateSwapChainDetour)) &&
             ok;
        factory->Release();
    } else {
        GVR_ERROR("probe CreateDXGIFactory1 failed: %s", log::FormatHresult(hr).c_str());
        ok = false;
    }

    IDXGIFactory2* factory2 = nullptr;
    hr = proxy::RealCreateDXGIFactory2(0, IID_PPV_ARGS(&factory2));
    if (SUCCEEDED(hr) && factory2 != nullptr) {
        HookDxgiOutputs(factory2);
        // Fallback/log-only per plan-legends.md -- Legends is expected to use
        // the legacy CreateSwapChain above, not this one.
        ok = g_createSwapChainForHwndHook.Install(
                 factory2, kCreateSwapChainForHwndIndex,
                 reinterpret_cast<void*>(&CreateSwapChainForHwndDetour)) &&
             ok;
        factory2->Release();
    } else {
        GVR_WARN("probe CreateDXGIFactory2 failed: %s", log::FormatHresult(hr).c_str());
        // Not fatal -- CreateSwapChainForHwnd is the fallback path, not the
        // primary one.
    }

    return ok;
}

}  // namespace

bool InstallDx12Hooks() {
    // The camera: read-only census until a Forza seam is proven
    // (hooks/forza_camera_hook.h). Non-fatal either way.
    forza::InstallCameraHook();

    // Command-list/resource hooks (Map, SetGraphicsRootConstantBufferView,
    // SetGraphicsRootDescriptorTable) are installed lazily, from the game's
    // real device, the first time CreateSwapChain fires -- see
    // EnsureDeviceHooksInstalled(). Only the factory-side hooks need to be in
    // place up front, before the game ever calls them.
    if (!ProbeFactoryHooks()) {
        GVR_ERROR("factory-side hook installation failed (CreateSwapChain)");
        return false;
    }
    GVR_INFO("dx12 hooks installed");
    return true;
}

void RemoveDx12Hooks() {
    xr12::StopHeadTracker();
    forza::RemoveCameraHook();
    g_createSrvHook.Remove();
    g_createCbvHook.Remove();
    g_createDescriptorHeapHook.Remove();
    g_mapHook.Remove();
    g_resetHook.Remove();
    g_setPipelineStateHook.Remove();
    g_setComputeRoot32BitConstantsHook.Remove();
    g_setComputeRoot32BitConstantHook.Remove();
    g_setRoot32BitConstantsHook.Remove();
    g_setRoot32BitConstantHook.Remove();
    g_setComputeDescTableHook.Remove();
    g_setComputeCbvHook.Remove();
    g_setDescTableHook.Remove();
    g_setCbvHook.Remove();
    g_present1Hook.Remove();
    g_presentHook.Remove();
    g_resizeBuffersHook.Remove();
    g_resizeBuffers1Hook.Remove();
    g_createSwapChainForHwndHook.Remove();
    g_createSwapChainHook.Remove();
}

}  // namespace fmvr::hooks12
