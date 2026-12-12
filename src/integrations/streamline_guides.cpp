// AFW guides from Forza Motorsport's own DLSS, through NVIDIA Streamline.
//
// Forza Motorsport loads sl.interposer.dll (Streamline 2.2.1, file version
// 2.2.1.0) at run time and looks its functions up by name; the exe has no
// static import of it (vrmod.py recon, 2026-12-10). So the game's
// GetProcAddress import is redirected (from DllMain, before the game's code
// runs), and three functions are wrapped when the game asks for them:
//
//   slSetTag(viewport, tags[], n, cmdBuffer)     -- remembers depth, motion
//                                                   vectors, input/output colour
//   slSetConstants(constants, frame, viewport)   -- remembers mvecScale, jitter,
//                                                   reset, depth inversion, camera
//   slEvaluateFeature(feature, frame, inputs[], n, cmdBuffer)
//                                                -- for DLSS (feature 0), hands
//                                                   the guides to the consumer on
//                                                   the game's command list, then
//                                                   runs DLSS as usual
//
// The Streamline structures are read by layout, not through the SDK headers
// (not vendored). Layout per the Streamline 2.x public headers, and NOT YET
// VERIFIED AGAINST THIS GAME: every field read is range-checked, the
// resources are confirmed as ID3D12Resource by QueryInterface under SEH, and
// the first calls are logged raw so the layout can be checked from
// forzavr.log (docs/ENGINE-NOTES.md, "Streamline"). If anything does not
// add up the hook passes calls through and reports why.
//
// sl::BaseStructure  { BaseStructure* next; StructType structType (16-byte GUID);
//                      size_t structVersion; }                                  32 bytes
// sl::ViewportHandle : Base { uint32_t value; }
// sl::Resource       : Base { char type; void* native @40; void* mem; void* view;
//                             uint32_t state @64; uint32_t width @68, height @72; ... }
// sl::ResourceTag    : Base { Resource* resource @32; uint32_t type @40;
//                             uint32_t lifecycle @44; const Extent* extent @48 }  56 bytes
// sl::Extent         { uint32_t top, left, width, height; }
// sl::Constants      : Base { float4x4 cameraViewToClip @32, clipToCameraView,
//                             clipToLensClip, clipToPrevClip, prevClipToClip;
//                             float2 jitterOffset @352; float2 mvecScale @360;
//                             float2 cameraPinholeOffset @368; float3 cameraPos @376,
//                             cameraUp @388, cameraRight @400, cameraFwd @412;
//                             float near @424, far @428, fov @432, aspect @436,
//                             mvInvalid @440; char depthInverted @444,
//                             cameraMotionIncluded @445, motionVectors3D @446,
//                             reset @447, orthographic @448, mvDilated @449,
//                             mvJittered @450 }   (Boolean: 0 false, 1 true, 2 invalid)

#include "integrations/upscaler_guides.h"

#include <windows.h>
#include <d3d12.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>

#include "common/import_hook.h"
#include "common/input_block.h"
#include "common/util/log.h"

namespace fmvr::guides {
namespace {

// --- Streamline ABI (see the header comment) --------------------------------

constexpr uint32_t kFeatureDlss = 0;
constexpr uint32_t kBufferDepth = 0;
constexpr uint32_t kBufferMotionVectors = 1;
constexpr uint32_t kBufferScalingInputColor = 3;
constexpr uint32_t kBufferScalingOutputColor = 4;
constexpr char kBooleanTrue = 1;

struct Guid16 {
    unsigned char bytes[16];
    bool operator==(const Guid16& other) const {
        return std::memcmp(bytes, other.bytes, sizeof(bytes)) == 0;
    }
};

struct SlBase {
    const SlBase* next;
    Guid16 type;
    size_t version;
};
static_assert(sizeof(SlBase) == 32);

struct SlExtent {
    uint32_t top, left, width, height;
};

constexpr size_t kResourceNative = 40;
constexpr size_t kResourceState = 64;
constexpr size_t kTagResource = 32;
constexpr size_t kTagType = 40;
constexpr size_t kTagExtent = 48;
constexpr size_t kTagStride = 56;
constexpr size_t kViewportValue = 32;

constexpr size_t kConstViewToClip = 32;
constexpr size_t kConstJitter = 352;
constexpr size_t kConstMvecScale = 360;
constexpr size_t kConstCameraPos = 376;
constexpr size_t kConstCameraUp = 388;
constexpr size_t kConstCameraRight = 400;
constexpr size_t kConstCameraFwd = 412;
constexpr size_t kConstNear = 424;
constexpr size_t kConstFar = 428;
constexpr size_t kConstFov = 432;
constexpr size_t kConstAspect = 436;
constexpr size_t kConstDepthInverted = 444;
constexpr size_t kConstReset = 447;
constexpr size_t kConstMvJittered = 450;
constexpr size_t kConstMinimumSize = 451;

using SetTagFn = int(__cdecl*)(const void* viewport, const void* tags, uint32_t count,
                               void* commandBuffer);
using SetConstantsFn = int(__cdecl*)(const void* constants, const void* frame,
                                     const void* viewport);
using EvaluateFn = int(__cdecl*)(uint32_t feature, const void* frame, const void** inputs,
                                 uint32_t count, void* commandBuffer);
using GetProcAddressFn = FARPROC(WINAPI*)(HMODULE, LPCSTR);

std::atomic<SetTagFn> g_setTag{nullptr};
std::atomic<SetConstantsFn> g_setConstants{nullptr};
std::atomic<EvaluateFn> g_evaluate{nullptr};
GetProcAddressFn g_getProcAddress = nullptr;

std::atomic<GuideCallback> g_consumer{nullptr};
std::atomic<void*> g_consumerContext{nullptr};
std::atomic<bool> g_hooked{false};
std::atomic<unsigned long long> g_evaluateCalls{0};
std::atomic<const char*> g_source{"DLSS not seen yet (turn DLSS on in the game's video options)"};

std::atomic<uint64_t> g_lastInput{0};
std::atomic<uint64_t> g_lastOutput{0};
std::atomic<ULONGLONG> g_lastTick{0};

// What slSetTag / slSetConstants left for the next evaluation. Forza uses
// one viewport; the most recent one wins. Render thread(s), so a mutex.
struct Tagged {
    ID3D12Resource* resource = nullptr;  // not retained: valid for this frame only
    uint32_t state = 0;
    SlExtent extent{};
    bool valid = false;
};
struct ViewportState {
    uint32_t viewport = UINT32_MAX;
    Tagged depth, motion, input, output;
    bool constantsValid = false;
    float jitter[2] = {};
    float mvecScale[2] = {};
    bool depthInverted = false;
    bool mvJittered = false;
    bool reset = false;
};
std::mutex g_mutex;
ViewportState g_state;
Guid16 g_viewportType{};
bool g_viewportTypeKnown = false;
Guid16 g_tagType{};
bool g_tagTypeKnown = false;

std::mutex g_cameraMutex;
DlssCamera g_camera{};
ULONGLONG g_cameraTick = 0;

// Raw-dump budget for verifying the layout from the log.
std::atomic<int> g_dumpTags{4};
std::atomic<int> g_dumpConstants{3};
std::atomic<int> g_dumpEvaluate{4};

void SetSource(const char* text) {
    if (g_source.exchange(text) != text) GVR_INFO("streamline: %s", text);
}

// --- Guarded reads ----------------------------------------------------------

bool SafeCopy(void* to, const void* from, size_t size) {
    if (from == nullptr) return false;
    __try {
        std::memcpy(to, from, size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

template <typename T>
bool Read(const void* base, size_t offset, T* out) {
    return SafeCopy(out, static_cast<const unsigned char*>(base) + offset, sizeof(T));
}

// `candidate` is an ID3D12Resource (QueryInterface under SEH). Returns it
// without a reference; the game owns it.
ID3D12Resource* AsResource(void* candidate) {
    if (candidate == nullptr) return nullptr;
    ID3D12Resource* resource = nullptr;
    __try {
        auto* unknown = static_cast<IUnknown*>(candidate);
        if (FAILED(unknown->QueryInterface(__uuidof(ID3D12Resource),
                                           reinterpret_cast<void**>(&resource)))) {
            return nullptr;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
    resource->Release();
    return resource;
}

// `candidate` is a D3D12 graphics command list. Returned without a reference.
ID3D12GraphicsCommandList* AsCommandList(void* candidate) {
    if (candidate == nullptr) return nullptr;
    ID3D12GraphicsCommandList* list = nullptr;
    __try {
        auto* unknown = static_cast<IUnknown*>(candidate);
        if (FAILED(unknown->QueryInterface(__uuidof(ID3D12GraphicsCommandList),
                                           reinterpret_cast<void**>(&list)))) {
            return nullptr;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
    list->Release();
    return list;
}

void DumpBytes(const char* label, const void* data, size_t size) {
    unsigned char bytes[96] = {};
    size = size < sizeof(bytes) ? size : sizeof(bytes);
    if (!SafeCopy(bytes, data, size)) {
        GVR_INFO("streamline: %s unreadable at %p", label, data);
        return;
    }
    char text[sizeof(bytes) * 3 + 1] = {};
    for (size_t i = 0; i < size; ++i) {
        _snprintf_s(text + i * 3, 4, _TRUNCATE, "%02x ", bytes[i]);
    }
    GVR_INFO("streamline: %s @%p: %s", label, data, text);
}

// One sl::ResourceTag at `tag`.
bool ReadTag(const void* tag, uint32_t* type, Tagged* out) {
    const void* slResource = nullptr;
    const SlExtent* extent = nullptr;
    void* native = nullptr;
    if (!Read(tag, kTagResource, &slResource) || !Read(tag, kTagType, type) ||
        !Read(tag, kTagExtent, &extent) || slResource == nullptr ||
        !Read(slResource, kResourceNative, &native) ||
        !Read(slResource, kResourceState, &out->state)) {
        return false;
    }
    out->resource = AsResource(native);
    if (out->resource == nullptr) return false;
    const D3D12_RESOURCE_DESC desc = out->resource->GetDesc();
    out->extent = SlExtent{0, 0, static_cast<uint32_t>(desc.Width), desc.Height};
    SlExtent given{};
    if (extent != nullptr && SafeCopy(&given, extent, sizeof(given)) && given.width != 0 &&
        given.height != 0 && given.left + given.width <= desc.Width &&
        given.top + given.height <= desc.Height) {
        out->extent = given;
    }
    out->valid = true;
    return true;
}

void RecordTag(uint32_t type, const Tagged& tagged, ViewportState* state) {
    switch (type) {
        case kBufferDepth: state->depth = tagged; break;
        case kBufferMotionVectors: state->motion = tagged; break;
        case kBufferScalingInputColor: state->input = tagged; break;
        case kBufferScalingOutputColor: state->output = tagged; break;
        default: break;
    }
}

// --- Detours ----------------------------------------------------------------

int __cdecl SetTagDetour(const void* viewport, const void* tags, uint32_t count,
                         void* commandBuffer) {
    const SetTagFn original = g_setTag.load();
    if (g_dumpTags.load() > 0 && g_dumpTags.fetch_sub(1) > 0) {
        GVR_INFO("streamline: slSetTag(viewport=%p, tags=%p, n=%u, cmd=%p)", viewport, tags,
                 count, commandBuffer);
        DumpBytes("viewport", viewport, 40);
        for (uint32_t i = 0; i < count && i < 6; ++i) {
            DumpBytes("tag", static_cast<const unsigned char*>(tags) + i * kTagStride, kTagStride);
        }
    }
    SlBase viewportBase{};
    uint32_t viewportValue = UINT32_MAX;
    if (tags != nullptr && count != 0 && count < 64 && Read(viewport, 0, &viewportBase) &&
        Read(viewport, kViewportValue, &viewportValue)) {
        std::lock_guard lock(g_mutex);
        g_viewportType = viewportBase.type;
        g_viewportTypeKnown = true;
        if (g_state.viewport != viewportValue) {
            g_state = ViewportState{};
            g_state.viewport = viewportValue;
        }
        for (uint32_t i = 0; i < count; ++i) {
            const void* tag = static_cast<const unsigned char*>(tags) + i * kTagStride;
            SlBase base{};
            if (!Read(tag, 0, &base)) break;
            if (!g_tagTypeKnown) {
                g_tagType = base.type;
                g_tagTypeKnown = true;
            } else if (!(base.type == g_tagType)) {
                SetSource("slSetTag tags do not match the expected layout; AFW unavailable");
                break;
            }
            uint32_t type = 0;
            Tagged tagged;
            if (ReadTag(tag, &type, &tagged)) RecordTag(type, tagged, &g_state);
        }
    }
    return original != nullptr ? original(viewport, tags, count, commandBuffer) : -1;
}

void RememberCamera(const void* constants) {
    DlssCamera camera{};
    if (!Read(constants, kConstCameraPos, &camera.position) ||
        !Read(constants, kConstCameraUp, &camera.up) ||
        !Read(constants, kConstCameraRight, &camera.right) ||
        !Read(constants, kConstCameraFwd, &camera.forward) ||
        !Read(constants, kConstNear, &camera.nearPlane) ||
        !Read(constants, kConstFar, &camera.farPlane) || !Read(constants, kConstFov, &camera.fov) ||
        !Read(constants, kConstAspect, &camera.aspect) ||
        !Read(constants, kConstViewToClip, &camera.viewToClip)) {
        return;
    }
    std::lock_guard lock(g_cameraMutex);
    g_camera = camera;
    g_cameraTick = ::GetTickCount64();
}

int __cdecl SetConstantsDetour(const void* constants, const void* frame, const void* viewport) {
    const SetConstantsFn original = g_setConstants.load();
    if (g_dumpConstants.load() > 0 && g_dumpConstants.fetch_sub(1) > 0) {
        float values[8] = {};
        Read(constants, kConstJitter, &values);  // jitter, mvecScale, pinhole, pos.xy
        float clip[3] = {};
        Read(constants, kConstNear, &clip);
        char flags[7] = {};
        Read(constants, kConstDepthInverted, &flags);
        GVR_INFO("streamline: slSetConstants jitter (%.3f, %.3f) mvecScale (%.6f, %.6f) "
                 "near %.4f far %.1f fov %.4f flags %d %d %d %d %d %d %d",
                 values[0], values[1], values[2], values[3], clip[0], clip[1], clip[2], flags[0],
                 flags[1], flags[2], flags[3], flags[4], flags[5], flags[6]);
    }
    uint32_t viewportValue = UINT32_MAX;
    float jitter[2] = {}, scale[2] = {};
    char depthInverted = 0, reset = 0, jittered = 0;
    SlBase base{};
    if (Read(constants, 0, &base) && Read(viewport, kViewportValue, &viewportValue) &&
        Read(constants, kConstJitter, &jitter) && Read(constants, kConstMvecScale, &scale) &&
        Read(constants, kConstDepthInverted, &depthInverted) &&
        Read(constants, kConstReset, &reset) && Read(constants, kConstMvJittered, &jittered) &&
        base.version >= 1 && std::isfinite(scale[0]) && std::isfinite(scale[1])) {
        static_assert(kConstMinimumSize > kConstMvJittered);
        std::lock_guard lock(g_mutex);
        if (g_state.viewport != viewportValue) {
            g_state = ViewportState{};
            g_state.viewport = viewportValue;
        }
        g_state.constantsValid = true;
        g_state.jitter[0] = jitter[0];
        g_state.jitter[1] = jitter[1];
        g_state.mvecScale[0] = scale[0];
        g_state.mvecScale[1] = scale[1];
        g_state.depthInverted = depthInverted == kBooleanTrue;
        g_state.reset = reset == kBooleanTrue;
        g_state.mvJittered = jittered == kBooleanTrue;
        RememberCamera(constants);
    }
    return original != nullptr ? original(constants, frame, viewport) : -1;
}

// Tags passed directly with the evaluation ("local tagging") override those
// from slSetTag.
void ReadEvaluateInputs(const void** inputs, uint32_t count, ViewportState* state) {
    for (uint32_t i = 0; i < count && i < 16; ++i) {
        const void* input = nullptr;
        if (!Read(inputs, i * sizeof(void*), &input) || input == nullptr) continue;
        // Inputs may be chained through `next` as well.
        for (int depth = 0; input != nullptr && depth < 8; ++depth) {
            SlBase base{};
            if (!Read(input, 0, &base)) break;
            if (g_tagTypeKnown && base.type == g_tagType) {
                uint32_t type = 0;
                Tagged tagged;
                if (ReadTag(input, &type, &tagged)) RecordTag(type, tagged, state);
            } else if (g_viewportTypeKnown && base.type == g_viewportType) {
                uint32_t value = UINT32_MAX;
                if (Read(input, kViewportValue, &value) && value != state->viewport) {
                    GVR_TRACE("streamline: evaluate for viewport %u, tags were for %u", value,
                              state->viewport);
                }
            }
            input = base.next;
        }
    }
}

void HandOver(ID3D12GraphicsCommandList* list, const ViewportState& state) {
    const GuideCallback consumer = g_consumer.load();
    if (!state.depth.valid || !state.motion.valid) {
        SetSource("DLSS runs, but its depth / motion vectors were not tagged where expected");
        return;
    }
    if (!state.constantsValid) {
        SetSource("DLSS runs, but its constants (motion-vector scale) were not seen");
        return;
    }
    Guides guides;
    guides.context = 0x534C0000ull | state.viewport;
    guides.commandList = list;
    guides.depth = state.depth.resource;
    guides.motion = state.motion.resource;
    guides.color = state.input.valid ? state.input.resource : state.depth.resource;
    const Tagged& colour = state.input.valid ? state.input : state.depth;
    guides.renderWidth = colour.extent.width;
    guides.renderHeight = colour.extent.height;
    guides.colorX = colour.extent.left;
    guides.colorY = colour.extent.top;
    guides.depthX = state.depth.extent.left;
    guides.depthY = state.depth.extent.top;
    guides.motionX = state.motion.extent.left;
    guides.motionY = state.motion.extent.top;
    if (state.output.valid) {
        guides.outputWidth = state.output.extent.width;
        guides.outputHeight = state.output.extent.height;
        guides.outputX = state.output.extent.left;
        guides.outputY = state.output.extent.top;
    }
    if (state.depthInverted) guides.initFlags |= kInvertedDepth;
    if (state.mvJittered) guides.initFlags |= kJitteredMotion;
    if (guides.outputWidth != 0 && state.motion.extent.width == guides.outputWidth &&
        guides.outputWidth != guides.renderWidth) {
        guides.initFlags |= kHighResolutionMotion;
    }
    // Streamline: mvecScale normalises a raw vector to a fraction of the
    // screen; AFW wants pixels of the motion texture.
    guides.motionScaleX = state.mvecScale[0] * static_cast<float>(state.motion.extent.width);
    guides.motionScaleY = state.mvecScale[1] * static_cast<float>(state.motion.extent.height);
    guides.jitterX = state.jitter[0];
    guides.jitterY = state.jitter[1];
    guides.reset = state.reset ? 1u : 0u;
    guides.depthState = state.depth.state;
    guides.motionState = state.motion.state;
    if (state.depth.state == UINT32_MAX || state.motion.state == UINT32_MAX) {
        SetSource("DLSS inputs carry no resource state; AFW cannot copy them safely");
        return;
    }
    NoteResolution(guides.renderWidth, guides.renderHeight, guides.outputWidth,
                   guides.outputHeight);
    SetSource("DLSS (Streamline) depth and motion vectors");
    if (consumer != nullptr) consumer(&guides, g_consumerContext.load());
}

int __cdecl EvaluateDetour(uint32_t feature, const void* frame, const void** inputs,
                           uint32_t count, void* commandBuffer) {
    const EvaluateFn original = g_evaluate.load();
    if (feature == kFeatureDlss) {
        g_evaluateCalls.fetch_add(1, std::memory_order_relaxed);
        if (g_dumpEvaluate.load() > 0 && g_dumpEvaluate.fetch_sub(1) > 0) {
            GVR_INFO("streamline: slEvaluateFeature(DLSS, inputs=%p, n=%u, cmd=%p)", inputs,
                     count, commandBuffer);
        }
        ViewportState state;
        {
            std::lock_guard lock(g_mutex);
            state = g_state;
        }
        ReadEvaluateInputs(inputs, count, &state);
        if (ID3D12GraphicsCommandList* verified = AsCommandList(commandBuffer)) {
            HandOver(verified, state);
        } else {
            SetSource("DLSS command buffer is not a D3D12 command list; AFW unavailable");
        }
    }
    return original != nullptr ? original(feature, frame, inputs, count, commandBuffer) : -1;
}

// --- Installation -----------------------------------------------------------

bool IsStreamline(HMODULE module) {
    wchar_t path[MAX_PATH] = {};
    const DWORD length = ::GetModuleFileNameW(module, path, MAX_PATH);
    if (length == 0 || length == MAX_PATH) return false;
    const wchar_t* name = path;
    for (const wchar_t* c = path; *c; ++c) {
        if (*c == L'\\' || *c == L'/') name = c + 1;
    }
    return ::_wcsicmp(name, L"sl.interposer.dll") == 0;
}

template <typename Fn>
FARPROC Wrap(FARPROC real, std::atomic<Fn>* original, void* detour, const char* name) {
    Fn expected = nullptr;
    original->compare_exchange_strong(expected, reinterpret_cast<Fn>(real));
    GVR_INFO("streamline: %s wrapped", name);
    return reinterpret_cast<FARPROC>(detour);
}

FARPROC WINAPI GetProcAddressDetour(HMODULE module, LPCSTR name) {
    const FARPROC real = g_getProcAddress(module, name);
    if (real == nullptr) return real;
    if (IS_INTRESOURCE(name) || name[0] != 's' || name[1] != 'l' || !IsStreamline(module)) {
        // Controller entry points the game looks up at run time (input block).
        return hooks12::OnGameGetProcAddress(module, name, real);
    }
    if (std::strcmp(name, "slSetTag") == 0) {
        return Wrap(real, &g_setTag, reinterpret_cast<void*>(&SetTagDetour), name);
    }
    if (std::strcmp(name, "slSetConstants") == 0) {
        return Wrap(real, &g_setConstants, reinterpret_cast<void*>(&SetConstantsDetour), name);
    }
    if (std::strcmp(name, "slEvaluateFeature") == 0) {
        g_hooked.store(true);
        return Wrap(real, &g_evaluate, reinterpret_cast<void*>(&EvaluateDetour), name);
    }
    return real;
}

}  // namespace

void SetGuideConsumer(GuideCallback callback, void* context) {
    g_consumerContext.store(context);
    g_consumer.store(callback);
}

void InstallEarly() {
    void** slot = FindImportSlot(::GetModuleHandleW(nullptr), "KERNEL32.dll", "GetProcAddress");
    if (slot == nullptr) {
        GVR_WARN("streamline: the game does not import GetProcAddress; DLSS guides unavailable");
        return;
    }
    g_getProcAddress = reinterpret_cast<GetProcAddressFn>(*slot);
    if (!WriteImport(slot, reinterpret_cast<void*>(&GetProcAddressDetour))) {
        GVR_WARN("streamline: could not redirect GetProcAddress; DLSS guides unavailable");
        g_getProcAddress = nullptr;
    }
}

void Poll() {
    static bool reported = false;
    if (reported || g_hooked.load()) return;
    static const ULONGLONG start = ::GetTickCount64();
    if (::GetTickCount64() - start < 30000) return;
    reported = true;
    if (::GetModuleHandleW(L"sl.interposer.dll") == nullptr) {
        SetSource("Streamline is not loaded (DLSS unavailable on this GPU or turned off)");
    } else if (g_getProcAddress == nullptr) {
        SetSource("Streamline loaded, but GetProcAddress was not redirected");
    } else {
        SetSource("Streamline loaded, but the game did not look up slEvaluateFeature "
                  "through the redirected GetProcAddress");
    }
}

bool Hooked() { return g_hooked.load(); }

unsigned long long EvaluateCalls() { return g_evaluateCalls.load(); }

const char* SourceText() { return g_source.load(); }

void NoteResolution(unsigned inputWidth, unsigned inputHeight, unsigned outputWidth,
                    unsigned outputHeight) {
    g_lastInput.store(static_cast<uint64_t>(inputWidth) << 32 | inputHeight);
    g_lastOutput.store(static_cast<uint64_t>(outputWidth) << 32 | outputHeight);
    g_lastTick.store(::GetTickCount64());
}

bool CurrentResolution(Resolution* resolution) {
    const ULONGLONG tick = g_lastTick.load();
    if (resolution == nullptr || tick == 0 || ::GetTickCount64() - tick > 1000) return false;
    const uint64_t input = g_lastInput.load();
    const uint64_t output = g_lastOutput.load();
    resolution->inputWidth = static_cast<unsigned>(input >> 32);
    resolution->inputHeight = static_cast<unsigned>(input & 0xFFFFFFFFu);
    resolution->outputWidth = static_cast<unsigned>(output >> 32);
    resolution->outputHeight = static_cast<unsigned>(output & 0xFFFFFFFFu);
    return resolution->inputWidth && resolution->inputHeight;
}

bool LastDlssCamera(DlssCamera* camera) {
    std::lock_guard lock(g_cameraMutex);
    if (camera == nullptr || g_cameraTick == 0 || ::GetTickCount64() - g_cameraTick > 1000) {
        return false;
    }
    *camera = g_camera;
    return true;
}

}  // namespace fmvr::guides
