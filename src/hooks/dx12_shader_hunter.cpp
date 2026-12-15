#include "hooks/dx12_shader_hunter.h"

#include <windows.h>

#include <d3d12.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "common/vtable_hook.h"
#include "common/util/log.h"
#include "common/util/paths.h"

namespace fmvr::hooks12 {
namespace {

// ID3D12Device: ... CreateCommandAllocator(9), CreateGraphicsPipelineState(10).
constexpr size_t kCreateGraphicsPipelineStateIndex = 10;
using PFN_CreateGraphicsPipelineState = HRESULT(STDMETHODCALLTYPE*)(
    ID3D12Device*, const D3D12_GRAPHICS_PIPELINE_STATE_DESC*, REFIID, void**);

const wchar_t kFileName[] = L"forzavr_hidden_shaders.txt";
constexpr int kCaptureFrames = 60;

VTableHook g_createPipelineHook;

// Guards everything below. Shared for the per-SetPipelineState lookup,
// exclusive for the rare changes.
std::shared_mutex g_mutex;
std::unordered_map<ID3D12PipelineState*, uint64_t> g_hashes;
std::unordered_set<uint64_t> g_hidden;      // permanent list
std::unordered_set<uint64_t> g_trialHidden; // hidden for the current question
std::unordered_set<uint64_t> g_captured;
std::vector<uint64_t> g_candidates;         // sorted; [g_low, g_high) still in play
size_t g_low = 0;
size_t g_high = 0;
int g_captureFramesLeft = 0;
bool g_hunting = false;

// True when any pipeline at all is being hidden or captured, so the common
// case costs the draw path one load.
std::atomic<bool> g_active{false};
std::atomic<bool> g_capturing{false};

// The last pipeline this thread set, and on which list. A command list is
// recorded by one thread at a time, so this is enough to know what a draw
// uses without a shared table.
thread_local ID3D12GraphicsCommandList* t_list = nullptr;
thread_local bool t_skip = false;
thread_local uint64_t t_hash = 0;      // 0: unknown pipeline
thread_local bool t_sceneTarget = false;
thread_local int t_exempt = 0;

uint64_t Fnv1a(const void* data, size_t size) {
    uint64_t hash = 1469598103934665603ull;
    const auto* bytes = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < size; ++i) {
        hash = (hash ^ bytes[i]) * 1099511628211ull;
    }
    return hash;
}

HRESULT STDMETHODCALLTYPE CreateGraphicsPipelineStateDetour(
    ID3D12Device* device, const D3D12_GRAPHICS_PIPELINE_STATE_DESC* desc, REFIID riid,
    void** pipeline) {
    const HRESULT hr = g_createPipelineHook.Original<PFN_CreateGraphicsPipelineState>()(
        device, desc, riid, pipeline);
    if (SUCCEEDED(hr) && desc != nullptr && pipeline != nullptr && *pipeline != nullptr &&
        desc->PS.pShaderBytecode != nullptr && desc->PS.BytecodeLength > 0) {
        // The pixel shader plus the blend setup: the same shader is used both
        // opaque and blended, and those are different things to hide.
        uint64_t hash = Fnv1a(desc->PS.pShaderBytecode, desc->PS.BytecodeLength);
        hash ^= Fnv1a(&desc->BlendState.RenderTarget[0], sizeof(desc->BlendState.RenderTarget[0]));
        std::unique_lock<std::shared_mutex> lock(g_mutex);
        g_hashes[static_cast<ID3D12PipelineState*>(*pipeline)] = hash;
    }
    return hr;
}

void RefreshActive() {
    g_active.store(!g_hidden.empty() || !g_trialHidden.empty());
}

// Hides the first half of what is still in play.
void SetTrial() {
    g_trialHidden.clear();
    const size_t middle = g_low + (g_high - g_low + 1) / 2;
    for (size_t i = g_low; i < middle; ++i) {
        g_trialHidden.insert(g_candidates[i]);
    }
    RefreshActive();
}

void SaveHidden() {
    FILE* file = nullptr;
    if (_wfopen_s(&file, ModuleFile(kFileName).c_str(), L"w") != 0 || file == nullptr) {
        return;
    }
    for (const uint64_t hash : g_hidden) {
        std::fprintf(file, "%016llX\n", static_cast<unsigned long long>(hash));
    }
    std::fclose(file);
}

void LoadHidden() {
    FILE* file = nullptr;
    if (_wfopen_s(&file, ModuleFile(kFileName).c_str(), L"r") != 0 || file == nullptr) {
        return;
    }
    unsigned long long hash = 0;
    while (fscanf_s(file, "%llx", &hash) == 1) {
        g_hidden.insert(hash);
    }
    std::fclose(file);
    RefreshActive();
    GVR_INFO("shader hunter: %zu hidden shader(s) loaded", g_hidden.size());
}

}  // namespace

bool InstallShaderHunterHooks(ID3D12Device* device) {
    {
        std::unique_lock<std::shared_mutex> lock(g_mutex);
        LoadHidden();
    }
    return g_createPipelineHook.Install(device, kCreateGraphicsPipelineStateIndex,
                                        reinterpret_cast<void*>(&CreateGraphicsPipelineStateDetour));
}

void ShaderHunterOnSetPipelineState(ID3D12GraphicsCommandList* list, ID3D12PipelineState* pso) {
    t_list = list;
    t_skip = false;
    t_hash = 0;
    if (t_exempt > 0 || (!g_capturing.load(std::memory_order_relaxed) &&
                         !g_active.load(std::memory_order_relaxed))) {
        return;
    }
    std::shared_lock<std::shared_mutex> lock(g_mutex);
    const auto found = g_hashes.find(pso);
    if (found == g_hashes.end()) {
        return;
    }
    t_hash = found->second;
    t_skip = g_hidden.count(t_hash) != 0 || g_trialHidden.count(t_hash) != 0;
}

bool ShaderHunterOnDraw(ID3D12GraphicsCommandList* list, unsigned elements) {
    if (t_list != list) {
        return false;
    }
    // More than a quad: full-screen passes and sprites are not what anyone
    // is hunting for.
    if (t_hash != 0 && t_sceneTarget && elements > 6 &&
        g_capturing.load(std::memory_order_relaxed)) {
        std::unique_lock<std::shared_mutex> lock(g_mutex);
        g_captured.insert(t_hash);
    }
    return t_skip;
}

bool ShaderHunterCapturing() {
    return g_capturing.load(std::memory_order_relaxed);
}

void ShaderHunterNoteTarget(bool sceneTarget) {
    t_sceneTarget = sceneTarget;
}

ShaderHunterExempt::ShaderHunterExempt() {
    ++t_exempt;
    t_skip = false;
    t_hash = 0;
}

ShaderHunterExempt::~ShaderHunterExempt() {
    --t_exempt;
    t_skip = false;
    t_hash = 0;
}

ShaderHuntStatus GetShaderHuntStatus() {
    std::shared_lock<std::shared_mutex> lock(g_mutex);
    ShaderHuntStatus status;
    status.knownPipelines = static_cast<int>(g_hashes.size());
    status.hiddenCount = static_cast<int>(g_hidden.size());
    status.capturing = g_captureFramesLeft > 0;
    status.hunting = g_hunting;
    status.remaining = static_cast<int>(g_high - g_low);
    status.hiddenNow = static_cast<int>(g_trialHidden.size());
    status.found = g_hunting && g_high - g_low == 1;
    status.foundHash = status.found ? g_candidates[g_low] : 0;
    return status;
}

void ShaderHuntStart() {
    std::unique_lock<std::shared_mutex> lock(g_mutex);
    g_hunting = false;
    g_trialHidden.clear();
    g_captured.clear();
    g_candidates.clear();
    g_low = g_high = 0;
    g_captureFramesLeft = kCaptureFrames;
    g_capturing.store(true);
    RefreshActive();
}

void ShaderHunterOnPresent() {
    if (!g_capturing.load(std::memory_order_relaxed)) {
        return;
    }
    std::unique_lock<std::shared_mutex> lock(g_mutex);
    if (--g_captureFramesLeft > 0) {
        return;
    }
    g_capturing.store(false);
    g_candidates.assign(g_captured.begin(), g_captured.end());
    // Already-hidden shaders are not candidates.
    g_candidates.erase(std::remove_if(g_candidates.begin(), g_candidates.end(),
                                      [](uint64_t hash) { return g_hidden.count(hash) != 0; }),
                       g_candidates.end());
    std::sort(g_candidates.begin(), g_candidates.end());
    g_low = 0;
    g_high = g_candidates.size();
    g_hunting = g_high > 0;
    GVR_INFO("shader hunter: captured %zu pipelines in use (%zu known in total)", g_high,
             g_hashes.size());
    if (g_hunting) {
        SetTrial();
    }
}

void ShaderHuntAnswer(bool disappeared) {
    std::unique_lock<std::shared_mutex> lock(g_mutex);
    if (!g_hunting || g_high - g_low <= 1) {
        return;
    }
    const size_t middle = g_low + (g_high - g_low + 1) / 2;
    if (disappeared) {
        g_high = middle;  // it is among the ones that were hidden
    } else {
        g_low = middle;
    }
    if (g_high - g_low == 1) {
        // Show the verdict: hide exactly the one that is left.
        g_trialHidden.clear();
        g_trialHidden.insert(g_candidates[g_low]);
        RefreshActive();
        GVR_INFO("shader hunter: narrowed to %016llX",
                 static_cast<unsigned long long>(g_candidates[g_low]));
    } else {
        SetTrial();
    }
}

void ShaderHuntKeepHidden() {
    std::unique_lock<std::shared_mutex> lock(g_mutex);
    if (g_hunting && g_high - g_low == 1) {
        g_hidden.insert(g_candidates[g_low]);
        SaveHidden();
        GVR_INFO("shader hunter: %016llX hidden permanently",
                 static_cast<unsigned long long>(g_candidates[g_low]));
    }
    g_hunting = false;
    g_trialHidden.clear();
    g_low = g_high = 0;
    RefreshActive();
}

void ShaderHuntCancel() {
    std::unique_lock<std::shared_mutex> lock(g_mutex);
    g_hunting = false;
    g_captureFramesLeft = 0;
    g_capturing.store(false);
    g_trialHidden.clear();
    g_low = g_high = 0;
    RefreshActive();
}

void ShaderHuntUnhideAll() {
    std::unique_lock<std::shared_mutex> lock(g_mutex);
    g_hidden.clear();
    SaveHidden();
    RefreshActive();
}

}  // namespace fmvr::hooks12
