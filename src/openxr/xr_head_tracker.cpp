#include "openxr/xr_head_tracker.h"

#include <windows.h>

#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <openxr/openxr_platform.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>

#include "common/xr_math.h"
#include "common/recenter_origin.h"
#include "hooks/dx12_hud_survey.h"
#include "hooks/frame_probe.h"
#include "openxr/hud_alpha_pass.h"
#include "openxr/mono_view.h"
#include "openxr/afr_pair.h"
#include "openxr/ofxr_layer.h"
#include "ui/overlay12.h"
#include "integrations/upscaler_guides.h"
#include "integrations/afw_inputs.h"
#include "openxr/afw_plugin.h"
#include "vr12_game.h"
#include "common/util/log.h"
#include "common/util/paths.h"
#include "vr12_settings.h"

namespace fmvr::xr12 {
namespace monoview = fmvr::xr12::mono;
namespace {

constexpr DWORD kRetryMs = 5000;
constexpr ULONGLONG kFreshMs = 500;

ID3D12Device* g_device = nullptr;
ID3D12CommandQueue* g_queue = nullptr;
std::atomic<bool> g_started{false};
std::atomic<bool> g_stop{false};
std::atomic<bool> g_recenterRequested{true};  // first tracked pose recentres
// "Set centre": move the origin to the head but keep the heading.
std::atomic<bool> g_recenterPositionRequested{false};
std::atomic<std::uint64_t> g_geometryGeneration{1};
std::uint64_t g_presentSerial = 0;  // guarded by g_poseMutex

// What the game has been asked to render next, and what the frame now being
// built was actually rendered with. Guarded by g_poseMutex.
struct EyeTarget {
    bool valid = false;
    int eye = 0;
    XrPosef raw{{0, 0, 0, 1}, {0, 0, 0}};        // in the session's LOCAL space
    XrPosef recentred{{0, 0, 0, 1}, {0, 0, 0}};  // relative to the recentre origin
    float tanHalfHorizontal = 0.0f;
    float tanHalfVertical = 0.0f;
    // This eye's own (asymmetric) field of view, with the fov scale applied.
    // Always inside the symmetric one above, which is what the game renders.
    XrFovf fov{};
    XrFovf otherFov{};
    XrPosef otherRaw{{0, 0, 0, 1}, {0, 0, 0}};
    XrPosef otherRecentred{{0, 0, 0, 1}, {0, 0, 0}};
    uint64_t serial = 0;
    uint64_t originGeneration = 0;
    bool baseValid = false;
    float base[16]{};
    float nearPlane = 0;
    float farPlane = 0;
    float unitsPerMetre = 1;
    XrVector3f seat{};
    std::uint64_t source = 0;
    PairGeometry geometry;
    float fovScale = 1.0f;
    int renderMode = 0;
    ULONGLONG tick = 0;
};
std::mutex g_poseMutex;
EyeTarget g_published;
// The point between the eyes, relative to the recentre origin.
XrVector3f g_headRecentred{0, 0, 0};
EyeTarget g_applied;
bool g_appliedPending = false;
afw::Inputs g_afwInputs;
std::atomic<const char*> g_afwStatus{"disabled"};
std::atomic<bool> g_afwFatal{false};

void SetAfwStatus(const char* status) {
    if (g_afwStatus.exchange(status) != status) GVR_INFO("AFW: %s", status);
}


// Recentre offset: yaw only, so recentring never tilts the horizon.
XrQuaternionf g_recenterRotation{0, 0, 0, 1};
XrVector3f g_recenterPosition{0, 0, 0};
uint64_t g_originGeneration = 0;  // g_poseMutex

std::atomic<bool> g_immersive{false};
std::atomic<bool> g_monoActive{false};
std::atomic<bool> g_markRequested{false};
// The runtime is asking for frames: the headset is connected and being worn.
// When it is not, the game is left alone (one normal view, HUD in place).
std::atomic<bool> g_headsetActive{false};

void __cdecl CaptureAfwGuides(const guides::Guides* incoming, void*) {
    if (!incoming || !afw::SupportedGame(vr12::CurrentGame().steamAppId) ||
        !vr12::GetSettings().afwEnabled.load() || !g_headsetActive.load() ||
        !g_immersive.load() || vr12::GetSettings().renderMode.load() != 0) return;
    uint64_t serial = 0;
    int eye = 0;
    {
        std::lock_guard lock(g_poseMutex);
        if (!g_appliedPending || !g_applied.baseValid) return;
        serial = g_applied.serial;
        eye = g_applied.eye;
    }
    g_afwInputs.Capture(*incoming, serial, eye);
}

// The game's real Present calls since the last timing line (OnPresented).
struct PresentTiming {
    double total = 0, worst = 0;
    unsigned calls = 0, slow = 0;  // slow: blocked for over 2 ms
    unsigned sync = 0;
};
std::mutex g_presentTimingMutex;
PresentTiming g_presentTiming;

// Performance readout for the overlay. Written on the present thread.
std::mutex g_statsMutex;
Stats g_stats;

double NowMs() {
    static LARGE_INTEGER frequency = [] {
        LARGE_INTEGER f;
        ::QueryPerformanceFrequency(&f);
        return f;
    }();
    LARGE_INTEGER counter;
    ::QueryPerformanceCounter(&counter);
    return static_cast<double>(counter.QuadPart) * 1000.0 / static_cast<double>(frequency.QuadPart);
}

float Smooth(float previous, double sample) {
    return previous <= 0.0f ? static_cast<float>(sample)
                            : previous + 0.1f * (static_cast<float>(sample) - previous);
}

const char* ResultName(XrInstance instance, XrResult result, char* buffer) {
    if (instance == XR_NULL_HANDLE || XR_FAILED(xrResultToString(instance, result, buffer))) {
        std::snprintf(buffer, XR_MAX_RESULT_STRING_SIZE, "XrResult %d", static_cast<int>(result));
    }
    return buffer;
}

#define XR_CHECK(instance, call)                                                      \
    do {                                                                              \
        const XrResult xrCheckResult = (call);                                        \
        if (XR_FAILED(xrCheckResult)) {                                               \
            char xrCheckName[XR_MAX_RESULT_STRING_SIZE];                              \
            GVR_ERROR("head tracker: %s failed: %s", #call,                           \
                      ResultName(instance, xrCheckResult, xrCheckName));              \
            return false;                                                             \
        }                                                                             \
    } while (0)

// The swapchain format the game's backbuffer can be copied into without a
// shader: CopyTextureRegion needs both formats in the same typeless family.
// Candidates in order of preference; the sRGB variant first, because the
// backbuffer holds display-encoded colour and the compositor has to be told.
std::vector<int64_t> CompatibleFormats(DXGI_FORMAT backbuffer) {
    switch (backbuffer) {
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
            return {DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, DXGI_FORMAT_R8G8B8A8_UNORM};
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
            return {DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, DXGI_FORMAT_B8G8R8A8_UNORM};
        case DXGI_FORMAT_R10G10B10A2_UNORM:
            return {DXGI_FORMAT_R10G10B10A2_UNORM};
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
            return {DXGI_FORMAT_R16G16B16A16_FLOAT};
        default:
            return {};
    }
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

// Everything below is guarded by g_sessionMutex: the tracker thread creates
// the session and handles its events, the game's present thread runs the
// frame loop.
std::mutex g_sessionMutex;

struct Tracker {
    XrInstance instance = XR_NULL_HANDLE;
    XrSystemId systemId = XR_NULL_SYSTEM_ID;
    XrSession session = XR_NULL_HANDLE;
    XrSpace localSpace = XR_NULL_HANDLE;
    XrSpace viewSpace = XR_NULL_HANDLE;
    XrEnvironmentBlendMode blendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    bool running = false;
    bool lost = false;
    bool restartRequired = false;

    // Frame loop.
    bool frameBegun = false;
    XrFrameState frameState{XR_TYPE_FRAME_STATE};
    int nextEye = 0;
    bool wasMono = false;
    OfxrLayer ofxr;
    AfrPair pair;
    bool pairMode = false;
    std::uint64_t pairSubmissions = 0;
    std::uint64_t pairResets = 0;
    double lastPairSubmit = 0;
    float pairMs = 0;
    bool diagnosticsAttempted = false;
    bool diagnosticsActive = false;
    double diagnosticsStart = 0;
    double diagnosticsLastLog = 0;
    double diagnosticsLastEntry = 0;
    double diagnosticsLastExit = 0;
    double diagnosticsGame = 0;
    double diagnosticsSubmit = 0;
    double diagnosticsWait = 0;
    double diagnosticsWorst = 0;
    unsigned diagnosticsSources = 0;
    std::uint64_t diagnosticsPairs = 0;
    std::uint64_t diagnosticsResets = 0;
    bool diagnosticsRace = false;  // the 30-second race budget has started
    // xrEndFrame accounting since the last diagnostic line, every mode.
    std::uint64_t endFrames = 0;
    std::uint64_t endFailures = 0;
    std::uint64_t emptyEnds = 0;
    std::uint64_t notRendered = 0;
    std::uint64_t quadLayers = 0;
    std::uint64_t projectionLayers = 0;

    // Copies of the game's backbuffer: one per eye for the immersive view,
    // one for the virtual screen.
    enum { kLeft = 0, kRight = 1, kScreen = 2, kHud = 3, kOverlay = 4,
           kOptiScaler = 5, kChainCount = 6 };
    struct Chain {
        XrSwapchain handle = XR_NULL_HANDLE;
        std::vector<XrSwapchainImageD3D12KHR> images;
        uint32_t width = 0;
        uint32_t height = 0;
        DXGI_FORMAT backbufferFormat = DXGI_FORMAT_UNKNOWN;
        DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
        bool failed = false;
        bool acquired = false;
        bool waited = false;
        uint32_t index = 0;
    };
    Chain chains[kChainCount];
    Microsoft::WRL::ComPtr<ID3D12Resource> optiOverlayInFlight;
    HudAlphaPass hudAlphaPass;
    HudAlphaPass hudLayerPass{HudAlphaPass::Source::kLinearAlpha};
    AfwPlugin afwPlugin;
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> afwRestoreAllocator;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> afwRestoreList;
    float afwOrigin[3]{};
    bool afwOriginSet = false;
    uint64_t afwLastSerial = 0;
    int afwLastEye = -1;
    uint64_t afwContext = 0;
    UINT afwRenderWidth = 0, afwRenderHeight = 0;
    UINT afwOutputWidth = 0, afwOutputHeight = 0;
    uint32_t afwFlags = 0;
    uint64_t afwOriginGeneration = 0;
    float afwUnits = 0, afwTanH = 0, afwTanV = 0;
    float afwMotionScaleX = 0, afwMotionScaleY = 0;
    int afwLastMode = 0;
    XrVector3f afwSeat{};

    // The frame each eye's swapchain currently holds.
    struct EyeImage {
        bool valid = false;
        XrPosef pose{{0, 0, 0, 1}, {0, 0, 0}};
        float tanHalfHorizontal = 0.0f;
        float tanHalfVertical = 0.0f;
        XrFovf fov{};
    };
    EyeImage eyeImages[2];
    bool wasImmersive = false;
    // When the HUD panel last got a fresh picture (NowMs), and for which
    // kind of 2D picture. Forza skips its HUD draws on some frames; the panel
    // then shows its previous image for a short while instead of vanishing,
    // which flickered the HUD and, with OFXR AER, changed the layer set and
    // reset OFXR's frame history (a re-initialisation stall each time).
    double hudPanelFreshMs = -1.0;
    bool hudPanelFullScreen = false;
    static constexpr double kHudPanelHoldMs = 250.0;

    ID3D12CommandAllocator* allocator = nullptr;
    ID3D12GraphicsCommandList* list = nullptr;
    ID3D12Fence* fence = nullptr;
    HANDLE fenceEvent = nullptr;
    UINT64 fenceValue = 0;
    bool gpuFailed = false;
    std::vector<ID3D12Resource*> retainedReadbacks;
    int announced = -1;  // last mode logged: 0 screen, 1 immersive

    // What the frames handed to xrEndFrame held since the last call.
    void LogFrameEnds() {
        GVR_INFO("frames ended: %llu (failed %llu), empty %llu, not rendered %llu; "
                 "layers: projection %llu, quad %llu; mode %s",
                 static_cast<unsigned long long>(endFrames),
                 static_cast<unsigned long long>(endFailures),
                 static_cast<unsigned long long>(emptyEnds),
                 static_cast<unsigned long long>(notRendered),
                 static_cast<unsigned long long>(projectionLayers),
                 static_cast<unsigned long long>(quadLayers),
                 announced == 1 ? "immersive" : announced == 0 ? "virtual screen" : "none yet");
        endFrames = endFailures = emptyEnds = notRendered = quadLayers = projectionLayers = 0;
    }

    void StopDiagnostics() {
        if (!diagnosticsActive) return;
        if (ofxr.SetDiagnosticLogging(false)) {
            diagnosticsActive = false;
            GVR_INFO("OFXR: diagnostic capture stopped");
        }
    }

    // OFXR's own flight log, and a line a second here, from the moment the
    // layer is loaded: the menus are shown before any race, and a menu
    // problem must leave evidence too. Capped at 3 minutes outside races;
    // the first race (re)starts it with a 30-second budget. ofxr_diagnostics = 1
    // keeps it on for the whole session.
    static constexpr double kMenuCaptureMs = 180000;
    static constexpr double kRaceCaptureMs = 30000;
    void RecordDiagnostics(double entry, double submitted, double exit) {
        if (!diagnosticsAttempted && ofxr.Loaded()) {
            diagnosticsAttempted = true;
            diagnosticsActive = ofxr.SetDiagnosticLogging(true);
            diagnosticsStart = diagnosticsLastLog = entry;
            diagnosticsLastEntry = 0;
            diagnosticsPairs = pairSubmissions;
            diagnosticsResets = pairResets;
            GVR_INFO("OFXR: diagnostic capture %s at startup; backend %d",
                     diagnosticsActive ? "started" : "failed", vr12::GetSettings().ofxrBackend.load());
        }
        // The first race gets its own capture even when the menu budget ran
        // out first (a long menu session used to leave the race unrecorded).
        if (pairMode && !diagnosticsRace && ofxr.Loaded()) {
            diagnosticsRace = true;
            if (!diagnosticsActive) {
                diagnosticsActive = ofxr.SetDiagnosticLogging(true);
                diagnosticsLastLog = entry;
                diagnosticsLastEntry = 0;
                diagnosticsSources = 0;
                diagnosticsGame = diagnosticsSubmit = diagnosticsWait = diagnosticsWorst = 0;
                diagnosticsPairs = pairSubmissions;
                diagnosticsResets = pairResets;
            }
            diagnosticsStart = entry;
            GVR_INFO("OFXR: first race; diagnostic capture %s for 30 seconds",
                     diagnosticsActive ? "runs" : "could not start");
        }
        if (diagnosticsActive) {
            if (diagnosticsLastEntry > 0) {
                ++diagnosticsSources;
                diagnosticsGame += entry - diagnosticsLastExit;
                diagnosticsSubmit += submitted - entry;
                diagnosticsWait += exit - submitted;
                diagnosticsWorst = (std::max)(diagnosticsWorst, entry - diagnosticsLastEntry);
            }
            if (entry - diagnosticsLastLog >= 1000 && diagnosticsSources > 0) {
                OfxrSnapshot snapshot;
                const bool read = ofxr.Loaded() && ofxr.ReadSnapshot(&snapshot);
                const double duration = entry - diagnosticsLastLog;
                GVR_INFO("OFXR timing: source %.1f fps, pairs %.1f fps, worst %.1f ms; "
                         "game %.1f, copy/end %.1f, wait/locate %.1f ms; resets +%llu; "
                         "provider snapshot=%d ready=%u pending=%u bypass=%u errors=%u; pairing=%d",
                         diagnosticsSources * 1000.0 / duration,
                         (pairSubmissions - diagnosticsPairs) * 1000.0 / duration,
                         diagnosticsWorst, diagnosticsGame / diagnosticsSources,
                         diagnosticsSubmit / diagnosticsSources, diagnosticsWait / diagnosticsSources,
                         static_cast<unsigned long long>(pairResets - diagnosticsResets),
                         read, snapshot.ready, snapshot.pending, snapshot.bypass, snapshot.errors,
                         pairMode);
                LogFrameEnds();
                diagnosticsLastLog = entry;
                diagnosticsPairs = pairSubmissions;
                diagnosticsResets = pairResets;
                diagnosticsSources = 0;
                diagnosticsGame = diagnosticsSubmit = diagnosticsWait = diagnosticsWorst = 0;
            }
            if (!vr12::GetSettings().ofxrDiagnostics.load() &&
                entry - diagnosticsStart >= (diagnosticsRace ? kRaceCaptureMs : kMenuCaptureMs)) {
                StopDiagnostics();
            }
        }
        if (!diagnosticsActive) RecordTiming(entry, submitted, exit);
        diagnosticsLastEntry = entry;
        diagnosticsLastExit = exit;
    }

    // Without the OFXR capture (no OFXR, or its budget spent): a line every
    // 5 seconds for the whole session, so a user's log shows what limits the
    // frame rate: the game's own time between Presents, the copy and
    // xrEndFrame, or the runtime's xrWaitFrame, and the display period the
    // runtime asks for (11.1 ms at 90 Hz, doubled when it throttles).
    static constexpr double kTimingLogMs = 5000;
    double timingLastLog = 0;
    double timingGame = 0, timingSubmit = 0, timingWait = 0, timingWorst = 0;
    double timingPeriodMin = 0, timingPeriodMax = 0;
    unsigned timingFrames = 0, timingSlow = 0;
    void RecordTiming(double entry, double submitted, double exit) {
        if (diagnosticsLastEntry > 0) {
            const double frame = entry - diagnosticsLastEntry;
            ++timingFrames;
            timingGame += entry - diagnosticsLastExit;
            timingSubmit += submitted - entry;
            timingWait += exit - submitted;
            timingWorst = (std::max)(timingWorst, frame);
            if (frameState.predictedDisplayPeriod > 0) {
                const double period = frameState.predictedDisplayPeriod / 1.0e6;
                timingPeriodMin = timingPeriodMin > 0 ? (std::min)(timingPeriodMin, period) : period;
                timingPeriodMax = (std::max)(timingPeriodMax, period);
                if (frame > period * 1.5) ++timingSlow;
            }
        }
        if (timingLastLog == 0) timingLastLog = entry;
        if (entry - timingLastLog < kTimingLogMs || timingFrames == 0) return;
        const double duration = entry - timingLastLog;
        GVR_INFO("timing: %.1f fps, worst %.1f ms, %u frames over 1.5 periods; "
                 "game %.1f, copy/end %.1f, wait/begin %.1f ms; runtime period %.1f-%.1f ms; "
                 "session %d, headset %d",
                 timingFrames * 1000.0 / duration, timingWorst, timingSlow,
                 timingGame / timingFrames, timingSubmit / timingFrames, timingWait / timingFrames,
                 timingPeriodMin, timingPeriodMax, running ? 1 : 0, g_headsetActive.load() ? 1 : 0);
        PresentTiming present;
        {
            std::lock_guard<std::mutex> lock(g_presentTimingMutex);
            std::swap(present, g_presentTiming);
        }
        // Part of the "game" time above. Long here: the monitor's refresh or
        // the driver holds the frame. Short does not clear the monitor: on
        // D3D12 the GPU queue can wait for a free backbuffer instead, which
        // the game then sees as a slow GPU (the "gpu:" line).
        GVR_INFO("present: blocked %.1f ms on average, worst %.1f ms, over 2 ms in %u of %u; "
                 "sync interval %u",
                 present.calls ? present.total / present.calls : 0.0, present.worst, present.slow,
                 present.calls, present.sync);
        guides::LogReflexTiming(timingFrames);
        frameprobe::OnTimingLine(timingFrames * 1000.0 / duration, timingPeriodMin);
        LogFrameEnds();
        timingLastLog = entry;
        timingGame = timingSubmit = timingWait = timingWorst = 0;
        timingPeriodMin = timingPeriodMax = 0;
        timingFrames = timingSlow = 0;
    }

    bool CreateInstance() {
        uint32_t count = 0;
        XR_CHECK(XR_NULL_HANDLE, xrEnumerateInstanceExtensionProperties(nullptr, 0, &count, nullptr));
        std::vector<XrExtensionProperties> extensions(count, {XR_TYPE_EXTENSION_PROPERTIES});
        XR_CHECK(XR_NULL_HANDLE, xrEnumerateInstanceExtensionProperties(nullptr, count, &count,
                                                                        extensions.data()));
        bool hasD3D12 = false;
        for (const XrExtensionProperties& extension : extensions) {
            hasD3D12 |= std::strcmp(extension.extensionName, XR_KHR_D3D12_ENABLE_EXTENSION_NAME) == 0;
        }
        if (!hasD3D12) {
            GVR_ERROR("head tracker: the active OpenXR runtime has no %s",
                      XR_KHR_D3D12_ENABLE_EXTENSION_NAME);
            return false;
        }

        const char* enabled[] = {XR_KHR_D3D12_ENABLE_EXTENSION_NAME};
        XrInstanceCreateInfo info{XR_TYPE_INSTANCE_CREATE_INFO};
        strcpy_s(info.applicationInfo.applicationName, "ForzaMotorsportVR");
        info.applicationInfo.applicationVersion = 1;
        info.applicationInfo.apiVersion = XR_API_VERSION_1_0;
        info.enabledExtensionCount = 1;
        info.enabledExtensionNames = enabled;
        XR_CHECK(XR_NULL_HANDLE, ofxr.CreateInstance(info, &instance));

        XrInstanceProperties properties{XR_TYPE_INSTANCE_PROPERTIES};
        if (XR_SUCCEEDED(xrGetInstanceProperties(instance, &properties))) {
            GVR_INFO("head tracker: OpenXR runtime '%s' %u.%u.%u", properties.runtimeName,
                     XR_VERSION_MAJOR(properties.runtimeVersion),
                     XR_VERSION_MINOR(properties.runtimeVersion),
                     XR_VERSION_PATCH(properties.runtimeVersion));
        }
        return true;
    }

    // False with `retry` set when there is simply no headset right now.
    bool CreateSession(bool* retry) {
        *retry = false;
        XrSystemGetInfo systemInfo{XR_TYPE_SYSTEM_GET_INFO};
        systemInfo.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
        const XrResult systemResult = xrGetSystem(instance, &systemInfo, &systemId);
        if (systemResult == XR_ERROR_FORM_FACTOR_UNAVAILABLE) {
            *retry = true;
            return false;
        }
        XR_CHECK(instance, systemResult);

        // The spec requires this call before xrCreateSession.
        XrGraphicsRequirementsD3D12KHR requirements{XR_TYPE_GRAPHICS_REQUIREMENTS_D3D12_KHR};
        // An extension function: the loader does not export it, it has to be looked up.
        PFN_xrGetD3D12GraphicsRequirementsKHR getRequirements = nullptr;
        XR_CHECK(instance,
                 xrGetInstanceProcAddr(instance, "xrGetD3D12GraphicsRequirementsKHR",
                                       reinterpret_cast<PFN_xrVoidFunction*>(&getRequirements)));
        XR_CHECK(instance, getRequirements(instance, systemId, &requirements));

        uint32_t blendCount = 0;
        XrEnvironmentBlendMode blendModes[8];
        if (XR_SUCCEEDED(xrEnumerateEnvironmentBlendModes(
                instance, systemId, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 8, &blendCount,
                blendModes)) &&
            blendCount > 0) {
            blendMode = blendModes[0];
        }

        XrGraphicsBindingD3D12KHR binding{XR_TYPE_GRAPHICS_BINDING_D3D12_KHR};
        binding.device = g_device;
        binding.queue = g_queue;
        XrSessionCreateInfo sessionInfo{XR_TYPE_SESSION_CREATE_INFO};
        sessionInfo.next = &binding;
        sessionInfo.systemId = systemId;
        XR_CHECK(instance, xrCreateSession(instance, &sessionInfo, &session));

        XrReferenceSpaceCreateInfo spaceInfo{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
        spaceInfo.poseInReferenceSpace.orientation.w = 1.0f;
        spaceInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
        XR_CHECK(instance, xrCreateReferenceSpace(session, &spaceInfo, &localSpace));
        spaceInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
        XR_CHECK(instance, xrCreateReferenceSpace(session, &spaceInfo, &viewSpace));

        GVR_INFO("head tracker: session created, waiting for the runtime to start it");
        return true;
    }

    void PollEvents() {
        XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
        while (xrPollEvent(instance, &event) == XR_SUCCESS) {
            if (event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
                const auto& changed = *reinterpret_cast<const XrEventDataSessionStateChanged*>(&event);
                GVR_INFO("head tracker: session state %d", static_cast<int>(changed.state));
                switch (changed.state) {
                    case XR_SESSION_STATE_READY: {
                        if (restartRequired || ofxr.ControlFailed()) {
                            running = false;
                            GVR_WARN("head tracker: session ready but VR requires a restart after failure");
                            break;
                        }
                        XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO};
                        begin.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                        running = XR_SUCCEEDED(xrBeginSession(session, &begin));
                        break;
                    }
                    case XR_SESSION_STATE_STOPPING:
                        CancelFrame("session stopping");
                        xrEndSession(session);
                        running = false;
                        frameBegun = false;
                        break;
                    case XR_SESSION_STATE_EXITING:
                    case XR_SESSION_STATE_LOSS_PENDING:
                        running = false;
                        lost = true;
                        break;
                    default:
                        break;
                }
            } else if (event.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) {
                running = false;
                lost = true;
            }
            event = {XR_TYPE_EVENT_DATA_BUFFER};
        }
    }

    // Waits for the runtime, begins a frame and publishes the eye the game
    // should render its next frame for.
    void WaitAndBegin() {
        if (frameBegun) {
            GVR_ERROR("head tracker: refused a nested xrBeginFrame");
            return;
        }
        frameState = {XR_TYPE_FRAME_STATE};
        const XrResult waited = xrWaitFrame(session, nullptr, &frameState);
        const XrResult begun = XR_SUCCEEDED(waited) ? xrBeginFrame(session, nullptr) : waited;
        if (XR_FAILED(waited) || XR_FAILED(begun)) {
            char name[XR_MAX_RESULT_STRING_SIZE];
            GVR_ERROR("head tracker: wait/begin failed: %s", ResultName(instance, begun, name));
            InvalidatePose();
            lost = true;
            return;
        }
        frameBegun = true;

        // Headset off or disconnected: publish nothing. The camera hook then
        // finds no fresh eye to render for and stops alternating eyes, and
        // the HUD is no longer split out, so the desktop shows the game as
        // normal until the headset is back.
        g_headsetActive.store(frameState.shouldRender == XR_TRUE);
        if (!frameState.shouldRender) {
            InvalidatePose();
            return;
        }
        if (!RefreshViews()) CancelFrame("tracking unavailable");
    }

    void InvalidatePose() {
        g_headsetActive.store(false);
        std::lock_guard<std::mutex> lock(g_poseMutex);
        g_published.valid = false;
        g_appliedPending = false;
    }

    bool RefreshViews() {
        XrViewLocateInfo locate{XR_TYPE_VIEW_LOCATE_INFO};
        locate.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        locate.displayTime = frameState.predictedDisplayTime;
        locate.space = localSpace;
        XrViewState viewState{XR_TYPE_VIEW_STATE};
        XrView views[2] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
        uint32_t count = 0;
        const XrViewStateFlags needed =
            XR_VIEW_STATE_ORIENTATION_VALID_BIT | XR_VIEW_STATE_POSITION_VALID_BIT;
        const XrResult result = xrLocateViews(session, &locate, &viewState, 2, &count, views);
        if (XR_FAILED(result) || count != 2 ||
            (viewState.viewStateFlags & needed) != needed) {
            GVR_WARN("head tracker: no valid stereo tracking sample (%d, %u views)",
                     static_cast<int>(result), count);
            InvalidatePose();
            return false;
        }

        // One symmetric frustum for both eyes, wide enough for either: the
        // game's camera has no known lens-shift parameter to express the
        // real, asymmetric ones.
        static bool fovLogged = false;
        if (!fovLogged) {
            for (int i = 0; i < 2; ++i) {
                const XrFovf& f = views[i].fov;
                GVR_INFO("head tracker: eye %d field of view: left %.1f right %.1f up %.1f down %.1f "
                         "degrees",
                         i, f.angleLeft * 57.29578f, f.angleRight * 57.29578f,
                         f.angleUp * 57.29578f, f.angleDown * 57.29578f);
            }
        }

        // Most headsets see further down than up (Quest 3: up 44, down 55
        // degrees). The game renders a symmetric frustum, capped at about 90.7
        // degrees high, around the view direction it is given; centred on
        // straight ahead the whole shortfall lands at the bottom of the eye
        // (a black bar). Pitch the rendered view to the middle of the eyes'
        // vertical range instead, and say so in the submitted pose, so what
        // the game cannot cover is split between the top and the bottom.
        const float tilt =
            vr12::GetSettings().centreView.load()
                ? 0.5f * ((std::max)(views[0].fov.angleUp, views[1].fov.angleUp) +
                          (std::min)(views[0].fov.angleDown, views[1].fov.angleDown))
                : 0.0f;
        if (std::fabs(tilt) > 1e-4f && std::fabs(tilt) < 0.5f) {
            const XrQuaternionf pitch = xrmath::FromAxisAngle({1.0f, 0.0f, 0.0f}, tilt);
            for (XrView& view : views) {
                view.pose.orientation =
                    xrmath::Normalize(xrmath::Multiply(view.pose.orientation, pitch));
                view.fov.angleUp -= tilt;
                view.fov.angleDown -= tilt;
            }
        }
        if (!fovLogged) {
            fovLogged = true;
            GVR_INFO("head tracker: rendered view pitched %.1f degrees to centre the eyes' "
                     "vertical field of view",
                     tilt * 57.29578f);
        }

        float tanH = 0.0f;
        float tanV = 0.0f;
        monoview::UnionTangents(views[0].fov, views[1].fov, &tanH, &tanV);

        const float fovScale = vr12::GetSettings().fovScale.load();
        tanH *= fovScale;
        tanV *= fovScale;
        {
            std::lock_guard<std::mutex> lock(g_statsMutex);
            g_stats.fovHorizontalDegrees = 2.0f * std::atan(tanH) * 57.29578f;
            g_stats.fovVerticalDegrees = 2.0f * std::atan(tanV) * 57.29578f;
        }

        const bool mono = vr12::GetSettings().renderMode.load() == 1;
        const int eye = mono ? 0 : pairMode ? pair.NextEye() : nextEye;
        nextEye = mono ? 0 : eye ^ 1;
        const auto scaled = [fovScale](const XrFovf& native) {
            return XrFovf{std::atan(std::tan(native.angleLeft) * fovScale),
                          std::atan(std::tan(native.angleRight) * fovScale),
                          std::atan(std::tan(native.angleUp) * fovScale),
                          std::atan(std::tan(native.angleDown) * fovScale)};
        };
        if (mono) {
            Publish(0, monoview::CentrePose(views[0].pose, views[1].pose), views[0].pose,
                    views[1].pose, tanH, tanV, scaled(views[0].fov), scaled(views[1].fov), true);
        } else {
            Publish(eye, views[eye].pose, views[0].pose, views[1].pose, tanH, tanV,
                    scaled(views[eye].fov), scaled(views[eye ^ 1].fov), false);
        }
        return true;
    }

    static void Publish(int eye, XrPosef raw, const XrPosef& left, const XrPosef& right,
                        float tanH, float tanV, const XrFovf& fov, const XrFovf& otherFov,
                        bool mono) {
        using namespace xrmath;
        std::lock_guard<std::mutex> lock(g_poseMutex);
        if (g_recenterRequested.exchange(false)) {
            ++g_originGeneration;
            // Recentre on the point between the eyes, not on whichever eye is up.
            g_recenterRotation = YawOnly(left.orientation);
            g_recenterPosition = XrVector3f{(left.position.x + right.position.x) * 0.5f,
                                            (left.position.y + right.position.y) * 0.5f,
                                            (left.position.z + right.position.z) * 0.5f};
            SaveRecenterOrigin(ModuleFile(kRecenterOriginFile),
                               {g_recenterRotation.y, g_recenterRotation.w,
                                g_recenterPosition.x, g_recenterPosition.y, g_recenterPosition.z});
            GVR_INFO("head tracker: recentred");
        }
        if (g_recenterPositionRequested.exchange(false)) {
            ++g_originGeneration;
            g_recenterPosition = XrVector3f{(left.position.x + right.position.x) * 0.5f,
                                            (left.position.y + right.position.y) * 0.5f,
                                            (left.position.z + right.position.z) * 0.5f};
            SaveRecenterOrigin(ModuleFile(kRecenterOriginFile),
                               {g_recenterRotation.y, g_recenterRotation.w,
                                g_recenterPosition.x, g_recenterPosition.y, g_recenterPosition.z});
        }
        const XrQuaternionf inverse = Conjugate(g_recenterRotation);
        const XrQuaternionf recentred = Normalize(Multiply(inverse, raw.orientation));
        if (mono) {
            // The picture is filed under this same pose, so it stays fixed in
            // the world (mono_view.h).
            const XrVector3f shift = monoview::NeckShift(recentred);
            const Vec3 local = Rotate(g_recenterRotation, Vec3{shift.x, shift.y, shift.z});
            raw.position.x -= local.x;
            raw.position.y -= local.y;
            raw.position.z -= local.z;
        }
        const Vec3 offset = Rotate(inverse, Vec3{raw.position.x - g_recenterPosition.x,
                                                 raw.position.y - g_recenterPosition.y,
                                                 raw.position.z - g_recenterPosition.z});
        const Vec3 head = Rotate(
            inverse, Vec3{(left.position.x + right.position.x) * 0.5f - g_recenterPosition.x,
                          (left.position.y + right.position.y) * 0.5f - g_recenterPosition.y,
                          (left.position.z + right.position.z) * 0.5f - g_recenterPosition.z});
        g_headRecentred = XrVector3f{head.x, head.y, head.z};
        g_published.valid = true;
        g_published.eye = eye;
        g_published.raw = raw;
        g_published.recentred.orientation = recentred;
        g_published.recentred.position = XrVector3f{offset.x, offset.y, offset.z};
        g_published.tanHalfHorizontal = tanH;
        g_published.tanHalfVertical = tanV;
        g_published.fov = fov;
        g_published.otherFov = otherFov;
        const auto& otherRaw = eye == 0 ? right : left;
        g_published.otherRaw = otherRaw;
        g_published.otherRecentred.orientation = Normalize(Multiply(inverse, otherRaw.orientation));
        const auto otherOffset = Rotate(inverse,
            Vec3{otherRaw.position.x - g_recenterPosition.x,
                 otherRaw.position.y - g_recenterPosition.y,
                 otherRaw.position.z - g_recenterPosition.z});
        g_published.otherRecentred.position = {otherOffset.x, otherOffset.y, otherOffset.z};
        static uint64_t serial = 0;
        g_published.serial = ++serial;
        g_published.originGeneration = g_originGeneration;
        g_published.baseValid = false;
        g_published.source = g_presentSerial + 1;
        g_published.geometry.generation = g_geometryGeneration.load();
        g_published.fovScale = vr12::GetSettings().fovScale.load();
        g_published.renderMode = vr12::GetSettings().renderMode.load();
        g_published.tick = ::GetTickCount64();
    }

    bool EnsureCopyObjects() {
        if (list != nullptr) {
            return fence != nullptr && fenceEvent != nullptr;
        }
        const auto failed = [this]() {
            if (rtvHeap != nullptr) rtvHeap->Release();
            if (fenceEvent != nullptr) ::CloseHandle(fenceEvent);
            if (fence != nullptr) fence->Release();
            if (list != nullptr) list->Release();
            if (allocator != nullptr) allocator->Release();
            rtvHeap = nullptr;
            fenceEvent = nullptr;
            fence = nullptr;
            list = nullptr;
            allocator = nullptr;
            return false;
        };
        if (FAILED(g_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                    IID_PPV_ARGS(&allocator))) ||
            FAILED(g_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                               IID_PPV_ARGS(&list))) ||
            FAILED(g_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) {
            GVR_ERROR("head tracker: could not create the D3D12 copy objects");
            return failed();
        }
        if (FAILED(list->Close())) {
            GVR_ERROR("head tracker: could not close initial GPU copy list");
            return failed();
        }
        fenceEvent = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (fenceEvent == nullptr) {
            GVR_ERROR("head tracker: could not create GPU fence event");
            return failed();
        }
        D3D12_DESCRIPTOR_HEAP_DESC rtvDesc{};
        rtvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        rtvDesc.NumDescriptors = 1;
        if (FAILED(g_device->CreateDescriptorHeap(&rtvDesc, IID_PPV_ARGS(&rtvHeap)))) {
            GVR_ERROR("head tracker: could not create the copy RTV heap");
            return failed();
        }
        return true;
    }

    bool WaitGpu() {
        if (gpuFailed) return false;
        if (fence == nullptr) return true;
        const UINT64 completed = fence->GetCompletedValue();
        if (completed == UINT64_MAX) {
            GVR_ERROR("head tracker: D3D12 device removed; retaining resources, VR disabled");
            gpuFailed = true;
            restartRequired = true;
            running = false;
            InvalidatePose();
            return false;
        }
        if (completed >= fenceValue) return true;
        if (FAILED(fence->SetEventOnCompletion(fenceValue, fenceEvent)) ||
            ::WaitForSingleObject(fenceEvent, 2000) != WAIT_OBJECT_0 ||
            fence->GetCompletedValue() == UINT64_MAX ||
            fence->GetCompletedValue() < fenceValue) {
            GVR_ERROR("head tracker: GPU fence did not complete; retaining resources, VR paused");
            running = false;
            restartRequired = true;
            InvalidatePose();
            return false;
        }
        return true;
    }

    bool BeginCopy() {
        if (!WaitGpu()) return false;
        if (FAILED(allocator->Reset()) || FAILED(list->Reset(allocator, nullptr))) {
            GVR_ERROR("head tracker: could not reset GPU copy commands");
            return false;
        }
        return true;
    }

    bool ExecuteCopy() {
        if (FAILED(list->Close())) {
            GVR_ERROR("head tracker: could not close GPU copy commands");
            return false;
        }
        ID3D12CommandList* lists[] = {list};
        g_queue->ExecuteCommandLists(1, lists);
        const UINT64 next = fenceValue + 1;
        if (FAILED(g_queue->Signal(fence, next))) {
            GVR_ERROR("head tracker: GPU queue signal failed; retaining resources, VR disabled");
            gpuFailed = true;
            restartRequired = true;
            running = false;
            InvalidatePose();
            return false;
        }
        fenceValue = next;
        return true;
    }

    // The backdrop behind the virtual screen: a tiny swapchain holding one
    // solid colour, shown on a huge head-locked quad that covers the view. A static
    // swapchain -- filled once, then reused every frame -- recreated only when
    // the colour changes.
    XrSwapchain backdrop = XR_NULL_HANDLE;
    bool backdropAcquired = false;
    bool backdropWaited = false;
    bool backdropReady = false;
    unsigned backdropColour = 0;
    ID3D12DescriptorHeap* rtvHeap = nullptr;

    bool WaitImage(XrSwapchain chain) {
        XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
        wait.timeout = XR_INFINITE_DURATION;
        const XrResult result = xrWaitSwapchainImage(chain, &wait);
        if (XR_FAILED(result) || result == XR_TIMEOUT_EXPIRED) {
            char name[XR_MAX_RESULT_STRING_SIZE];
            GVR_ERROR("head tracker: swapchain image wait did not complete: %s",
                      ResultName(instance, result, name));
            return false;
        }
        return true;
    }

    bool ReleaseBackdrop() {
        if (!backdropAcquired) return true;
        if (!backdropWaited) {
            if (!WaitImage(backdrop)) return false;
            backdropWaited = true;
        }
        XrSwapchainImageReleaseInfo release{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        XR_CHECK(instance, xrReleaseSwapchainImage(backdrop, &release));
        backdropAcquired = backdropWaited = false;
        return true;
    }

    bool EnsureBackdrop(unsigned colour) {
        if (backdropReady && backdrop != XR_NULL_HANDLE && colour == backdropColour) {
            return true;
        }
        if (!EnsureCopyObjects() || rtvHeap == nullptr) {
            return false;
        }
        if (backdrop != XR_NULL_HANDLE) {
            if (!WaitGpu() || !ReleaseBackdrop()) return false;
            XR_CHECK(instance, xrDestroySwapchain(backdrop));
            backdrop = XR_NULL_HANDLE;
        }
        backdropReady = false;
        // The same sRGB format the other swapchains ended up with, if any;
        // otherwise the common one.
        DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        for (const Chain& chain : chains) {
            if (chain.handle != XR_NULL_HANDLE) {
                format = chain.format;
            }
        }
        XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        info.createFlags = XR_SWAPCHAIN_CREATE_STATIC_IMAGE_BIT;
        info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
        info.format = format;
        info.sampleCount = 1;
        info.width = 16;
        info.height = 16;
        info.faceCount = 1;
        info.arraySize = 1;
        info.mipCount = 1;
        XR_CHECK(instance, xrCreateSwapchain(session, &info, &backdrop));

        XrSwapchainImageD3D12KHR image{XR_TYPE_SWAPCHAIN_IMAGE_D3D12_KHR};
        uint32_t count = 0;
        XR_CHECK(instance, xrEnumerateSwapchainImages(
                               backdrop, 1, &count,
                               reinterpret_cast<XrSwapchainImageBaseHeader*>(&image)));
        if (count != 1 || image.texture == nullptr) {
            GVR_ERROR("head tracker: invalid static backdrop image");
            return false;
        }
        uint32_t index = 0;
        XR_CHECK(instance, xrAcquireSwapchainImage(backdrop, nullptr, &index));
        backdropAcquired = true;
        if (index != 0) {
            GVR_ERROR("head tracker: invalid static backdrop image index");
            return false;
        }
        if (!WaitImage(backdrop)) return false;
        backdropWaited = true;
        if (!BeginCopy()) return false;
        const D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtvHeap->GetCPUDescriptorHandleForHeapStart();
        D3D12_RENDER_TARGET_VIEW_DESC rtvDesc{};
        rtvDesc.Format = format;
        rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
        g_device->CreateRenderTargetView(image.texture, &rtvDesc, rtv);
        // The colour is given as it should look (display-encoded). An sRGB
        // target encodes on write, so it is cleared with the decoded value.
        const bool srgb = format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
                          format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
        const auto channel = [srgb](unsigned value) {
            const float c = static_cast<float>(value & 0xFF) / 255.0f;
            if (!srgb) {
                return c;
            }
            return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
        };
        const FLOAT clear[4] = {channel(colour >> 16), channel(colour >> 8), channel(colour), 1.0f};
        list->ClearRenderTargetView(rtv, clear, 0, nullptr);
        if (!ExecuteCopy() || !ReleaseBackdrop()) return false;
        backdropColour = colour;
        backdropReady = true;
        GVR_INFO("head tracker: background colour #%06X", colour);
        return true;
    }

    bool EnsureSwapchain(Chain& chain, const D3D12_RESOURCE_DESC& backbuffer) {
        const uint32_t wantWidth = static_cast<uint32_t>(backbuffer.Width);
        const bool same = wantWidth == chain.width && backbuffer.Height == chain.height &&
                          backbuffer.Format == chain.backbufferFormat;
        if (same && chain.handle != XR_NULL_HANDLE) {
            return true;
        }
        if (same && chain.failed) {
            return false;  // already reported for this backbuffer
        }
        if (chain.acquired) {
            GVR_ERROR("head tracker: refused to resize an acquired swapchain");
            return false;
        }
        if (!WaitGpu()) return false;
        if (!DestroySwapchain(chain)) return false;
        chain.width = wantWidth;
        chain.height = backbuffer.Height;
        chain.backbufferFormat = backbuffer.Format;
        chain.failed = true;

        uint32_t count = 0;
        XR_CHECK(instance, xrEnumerateSwapchainFormats(session, 0, &count, nullptr));
        std::vector<int64_t> supported(count);
        XR_CHECK(instance, xrEnumerateSwapchainFormats(session, count, &count, supported.data()));
        int64_t format = 0;
        for (const int64_t candidate : CompatibleFormats(backbuffer.Format)) {
            for (const int64_t have : supported) {
                if (have == candidate && format == 0) {
                    format = candidate;
                }
            }
        }
        if (format == 0 || backbuffer.SampleDesc.Count != 1) {
            GVR_ERROR("head tracker: backbuffer format %d (x%u) cannot be copied to any swapchain "
                      "format the runtime offers; nothing will be shown in the headset",
                      static_cast<int>(backbuffer.Format), backbuffer.SampleDesc.Count);
            return false;
        }

        XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT |
                          XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
        info.format = format;
        info.sampleCount = 1;
        info.width = chain.width;
        info.height = chain.height;
        info.faceCount = 1;
        info.arraySize = 1;
        info.mipCount = 1;
        XR_CHECK(instance, xrCreateSwapchain(session, &info, &chain.handle));

        XR_CHECK(instance, xrEnumerateSwapchainImages(chain.handle, 0, &count, nullptr));
        chain.images.assign(count, {XR_TYPE_SWAPCHAIN_IMAGE_D3D12_KHR});
        XR_CHECK(instance,
                 xrEnumerateSwapchainImages(
                     chain.handle, count, &count,
                     reinterpret_cast<XrSwapchainImageBaseHeader*>(chain.images.data())));

        chain.failed = false;
        chain.format = static_cast<DXGI_FORMAT>(format);
        GVR_INFO("head tracker: headset swapchain %d: %ux%u, format %lld (backbuffer format %d)",
                 static_cast<int>(&chain - chains), chain.width, chain.height,
                 static_cast<long long>(format), static_cast<int>(backbuffer.Format));
        return true;
    }

    // Copies the frame the game is about to present into a headset swapchain.
    bool CopyBackbuffer(IDXGISwapChain* gameSwapChain, Chain& chain, bool hold = false) {
        IDXGISwapChain3* swapChain3 = nullptr;
        if (FAILED(gameSwapChain->QueryInterface(IID_PPV_ARGS(&swapChain3)))) {
            return false;
        }
        ID3D12Resource* backbuffer = nullptr;
        const HRESULT hr =
            swapChain3->GetBuffer(swapChain3->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&backbuffer));
        swapChain3->Release();
        if (FAILED(hr)) {
            return false;
        }
        // At Present the backbuffer is in the PRESENT state.
        const bool copied = CopyTexture(backbuffer, D3D12_RESOURCE_STATE_PRESENT, chain, hold);
        backbuffer->Release();
        return copied;
    }

    // Draws the HUD-only backbuffer into the HUD swapchain, giving it the
    // alpha channel the game does not write.
    bool RenderHud(IDXGISwapChain* gameSwapChain, Chain& chain) {
        IDXGISwapChain3* swapChain3 = nullptr;
        if (FAILED(gameSwapChain->QueryInterface(IID_PPV_ARGS(&swapChain3)))) {
            return false;
        }
        ID3D12Resource* backbuffer = nullptr;
        const HRESULT hr =
            swapChain3->GetBuffer(swapChain3->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&backbuffer));
        swapChain3->Release();
        if (FAILED(hr)) {
            return false;
        }

        bool drawn = false;
        if (EnsureCopyObjects() && EnsureSwapchain(chain, backbuffer->GetDesc()) &&
            AcquireImage(chain) && BeginCopy()) {
            drawn = hudAlphaPass.Record(g_device, list, backbuffer,
                                        chain.images[chain.index].texture, chain.format);
            if (drawn) drawn = ExecuteCopy();
            else list->Close();
        }
        if (chain.acquired && (drawn || WaitGpu())) {
            const bool released = ReleaseImage(chain);
            drawn = drawn && released;
        }
        backbuffer->Release();
        return drawn;
    }

    // Forza's race HUD (hooks12::TakeHudTexture, in RENDER_TARGET, left in
    // it) into the HUD swapchain.
    bool RenderHudLayer(ID3D12Resource* hud, Chain& chain) {
        bool drawn = false;
        // The pass draws into the panel, so the panel takes an 8-bit format
        // whatever the HUD texture's (RGBA16F) is.
        D3D12_RESOURCE_DESC panelDesc = hud->GetDesc();
        panelDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        if (EnsureCopyObjects() && EnsureSwapchain(chain, panelDesc)) {
            uint32_t index = 0;
            XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
            wait.timeout = XR_INFINITE_DURATION;
            if (XR_SUCCEEDED(xrAcquireSwapchainImage(chain.handle, nullptr, &index))) {
                if (XR_SUCCEEDED(xrWaitSwapchainImage(chain.handle, &wait))) {
                    if (fence->GetCompletedValue() < fenceValue) {
                        fence->SetEventOnCompletion(fenceValue, fenceEvent);
                        ::WaitForSingleObject(fenceEvent, 1000);
                    }
                    allocator->Reset();
                    list->Reset(allocator, nullptr);
                    drawn = hudLayerPass.Record(g_device, list, hud, chain.images[index].texture,
                                                chain.format, D3D12_RESOURCE_STATE_RENDER_TARGET);
                    list->Close();
                    if (drawn) {
                        ID3D12CommandList* lists[] = {list};
                        g_queue->ExecuteCommandLists(1, lists);
                        g_queue->Signal(fence, ++fenceValue);
                    }
                }
                XrSwapchainImageReleaseInfo release{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
                xrReleaseSwapchainImage(chain.handle, &release);
            }
        }
        return drawn;
    }

    // Copies `source` (currently in `sourceState`, and left in it) into the
    // next image of a headset swapchain.
    bool AcquireImage(Chain& chain) {
        if (!chain.acquired) {
            XR_CHECK(instance, xrAcquireSwapchainImage(chain.handle, nullptr, &chain.index));
            chain.acquired = true;
        }
        if (!chain.waited) {
            if (!WaitImage(chain.handle)) return false;
            chain.waited = true;
        }
        if (chain.index >= chain.images.size()) {
            GVR_ERROR("head tracker: runtime returned an invalid swapchain image index");
            return false;
        }
        return true;
    }

    bool ReleaseImage(Chain& chain) {
        if (!chain.acquired) return true;
        if (!chain.waited && !AcquireImage(chain)) {
            lost = true;
            return false;
        }
        XrSwapchainImageReleaseInfo release{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        XR_CHECK(instance, xrReleaseSwapchainImage(chain.handle, &release));
        chain.acquired = chain.waited = false;
        return true;
    }

    bool ReleasePairImages() {
        if (!WaitGpu()) return false;
        const bool left = ReleaseImage(chains[kLeft]);
        const bool right = ReleaseImage(chains[kRight]);
        return left && right;
    }

    bool CompleteReadback(ID3D12Resource* readback) {
        const bool executed = ExecuteCopy();
        const bool completed = WaitGpu();
        if (!executed || !completed) {
            if (completed) readback->Release();
            else retainedReadbacks.push_back(readback);
            return false;
        }
        return true;
    }

    bool ResetPair(const char* reason) {
        if (pair.Pending() || chains[kLeft].acquired || chains[kRight].acquired) {
            ++pairResets;
            GVR_INFO("OFXR: cancel fresh pair: %s (reset %llu)", reason,
                     static_cast<unsigned long long>(pairResets));
        }
        pair.Reset();
        lastPairSubmit = 0;
        pairMs = 0;
        eyeImages[0].valid = eyeImages[1].valid = false;
        nextEye = 0;
        const bool disabled = ofxr.Enable(false);
        const bool released = ReleasePairImages();
        const bool backdropReleased = WaitGpu() && ReleaseBackdrop();
        if (!disabled || !released || !backdropReleased) {
            running = false;
            InvalidatePose();
        }
        return disabled && released && backdropReleased;
    }

    void CancelFrame(const char* reason) {
        ResetPair(reason);
        if (frameBegun) {
            XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};
            end.displayTime = frameState.predictedDisplayTime;
            end.environmentBlendMode = blendMode;
            const XrResult result = xrEndFrame(session, &end);
            if (XR_FAILED(result)) {
                GVR_ERROR("head tracker: canceled frame end failed (%d)", static_cast<int>(result));
                lost = true;
            }
            frameBegun = false;
        }
        InvalidatePose();
    }

    bool CopyTexture(ID3D12Resource* backbuffer, D3D12_RESOURCE_STATES sourceState,
                     Chain& chain, bool hold = false) {
        if (!EnsureCopyObjects()) return false;
        if (hold && !pair.Pending()) {
            const auto desc = backbuffer->GetDesc();
            if (!EnsureSwapchain(chains[kLeft], desc) || !EnsureSwapchain(chains[kRight], desc) ||
                !AcquireImage(chains[kLeft]) || !AcquireImage(chains[kRight])) return false;
        } else if (!EnsureSwapchain(chain, backbuffer->GetDesc())) {
            return false;
        }
        if (!AcquireImage(chain)) return false;
        bool copied = false;
        if (BeginCopy()) {
            ID3D12Resource* target = chain.images[chain.index].texture;
            D3D12_RESOURCE_BARRIER toCopy[2] = {
                Transition(backbuffer, sourceState, D3D12_RESOURCE_STATE_COPY_SOURCE),
                Transition(target, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_DEST)};
            const bool alreadyCopySource = sourceState == D3D12_RESOURCE_STATE_COPY_SOURCE;
            list->ResourceBarrier(alreadyCopySource ? 1 : 2, toCopy + (alreadyCopySource ? 1 : 0));
            D3D12_TEXTURE_COPY_LOCATION source{};
            source.pResource = backbuffer;
            source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            D3D12_TEXTURE_COPY_LOCATION destination{};
            destination.pResource = target;
            destination.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
            D3D12_RESOURCE_BARRIER fromCopy[2] = {
                Transition(backbuffer, D3D12_RESOURCE_STATE_COPY_SOURCE, sourceState),
                Transition(target, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_RENDER_TARGET)};
            list->ResourceBarrier(alreadyCopySource ? 1 : 2, fromCopy + (alreadyCopySource ? 1 : 0));
            copied = ExecuteCopy();
        }
        if (!hold) {
            const bool released = (copied || WaitGpu()) && ReleaseImage(chain);
            return copied && released;
        }
        return copied;
    }

    // Forza's HUD layer (hooks12::TakeHudTexture): the backbuffer holds the
    // scene alone, copied here into a texture of our own so the rest of the
    // frame treats it as a split scene (COPY_DEST between uses).
    ID3D12Resource* ownScene = nullptr;
    D3D12_RESOURCE_DESC ownSceneDesc{};
    ID3D12Resource* SceneFromBackbuffer(IDXGISwapChain* gameSwapChain) {
        IDXGISwapChain3* swapChain3 = nullptr;
        if (!EnsureCopyObjects() || FAILED(gameSwapChain->QueryInterface(IID_PPV_ARGS(&swapChain3)))) {
            return nullptr;
        }
        ID3D12Resource* backbuffer = nullptr;
        swapChain3->GetBuffer(swapChain3->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&backbuffer));
        swapChain3->Release();
        if (backbuffer == nullptr) {
            return nullptr;
        }
        const D3D12_RESOURCE_DESC desc = backbuffer->GetDesc();
        if (ownScene == nullptr || ownSceneDesc.Width != desc.Width ||
            ownSceneDesc.Height != desc.Height || ownSceneDesc.Format != desc.Format) {
            ownScene = nullptr;  // leaked: a frame in flight may still use it
            D3D12_HEAP_PROPERTIES heap{};
            heap.Type = D3D12_HEAP_TYPE_DEFAULT;
            D3D12_RESOURCE_DESC sceneDesc = desc;
            sceneDesc.Flags = D3D12_RESOURCE_FLAG_NONE;
            if (FAILED(g_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &sceneDesc,
                                                         D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                         IID_PPV_ARGS(&ownScene)))) {
                ownScene = nullptr;
                backbuffer->Release();
                return nullptr;
            }
            ownSceneDesc = desc;
        }
        if (fence->GetCompletedValue() < fenceValue) {
            fence->SetEventOnCompletion(fenceValue, fenceEvent);
            ::WaitForSingleObject(fenceEvent, 1000);
        }
        allocator->Reset();
        list->Reset(allocator, nullptr);
        D3D12_RESOURCE_BARRIER toCopy =
            Transition(backbuffer, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
        list->ResourceBarrier(1, &toCopy);
        list->CopyResource(ownScene, backbuffer);
        D3D12_RESOURCE_BARRIER back =
            Transition(backbuffer, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
        list->ResourceBarrier(1, &back);
        list->Close();
        ID3D12CommandList* lists[] = {list};
        g_queue->ExecuteCommandLists(1, lists);
        g_queue->Signal(fence, ++fenceValue);
        backbuffer->Release();
        return ownScene;
    }

    // Diagnostic (F11 while the HUD is split): what did the game's HUD pass
    // leave in the backbuffer's alpha channel? Decides how the HUD panel has
    // to be blended.
    void ProbeHudAlpha(IDXGISwapChain* gameSwapChain) {
        IDXGISwapChain3* swapChain3 = nullptr;
        ID3D12Resource* backbuffer = nullptr;
        if (!EnsureCopyObjects() || FAILED(gameSwapChain->QueryInterface(IID_PPV_ARGS(&swapChain3)))) {
            return;
        }
        swapChain3->GetBuffer(swapChain3->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&backbuffer));
        swapChain3->Release();
        if (backbuffer == nullptr) {
            return;
        }
        const D3D12_RESOURCE_DESC desc = backbuffer->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
        UINT64 total = 0;
        g_device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &total);

        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC bufferDesc{};
        bufferDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bufferDesc.Width = total;
        bufferDesc.Height = 1;
        bufferDesc.DepthOrArraySize = 1;
        bufferDesc.MipLevels = 1;
        bufferDesc.SampleDesc.Count = 1;
        bufferDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ID3D12Resource* readback = nullptr;
        if (SUCCEEDED(g_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &bufferDesc,
                                                        D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                        IID_PPV_ARGS(&readback)))) {
            if (!BeginCopy()) {
                readback->Release();
                backbuffer->Release();
                return;
            }
            D3D12_RESOURCE_BARRIER barrier = Transition(backbuffer, D3D12_RESOURCE_STATE_PRESENT,
                                                        D3D12_RESOURCE_STATE_COPY_SOURCE);
            list->ResourceBarrier(1, &barrier);
            D3D12_TEXTURE_COPY_LOCATION source{};
            source.pResource = backbuffer;
            source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            D3D12_TEXTURE_COPY_LOCATION destination{};
            destination.pResource = readback;
            destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            destination.PlacedFootprint = footprint;
            list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
            barrier = Transition(backbuffer, D3D12_RESOURCE_STATE_COPY_SOURCE,
                                 D3D12_RESOURCE_STATE_PRESENT);
            list->ResourceBarrier(1, &barrier);
            if (!CompleteReadback(readback)) {
                backbuffer->Release();
                return;
            }

            void* mapped = nullptr;
            if (SUCCEEDED(readback->Map(0, nullptr, &mapped))) {
                // Among pixels the HUD coloured: how many have alpha 0, 255, or between;
                // and among untouched (black) pixels, how many have non-zero alpha.
                unsigned lit = 0, litZero = 0, litFull = 0, litMid = 0, dark = 0, darkAlpha = 0;
                unsigned long long litAlphaSum = 0;
                for (UINT y = 0; y < desc.Height; y += 4) {
                    const uint8_t* row = static_cast<const uint8_t*>(mapped) + footprint.Offset +
                                         static_cast<size_t>(y) * footprint.Footprint.RowPitch;
                    for (UINT x = 0; x < desc.Width; x += 4) {
                        const uint8_t* p = row + x * 4;
                        if (p[0] > 24 || p[1] > 24 || p[2] > 24) {
                            ++lit;
                            litAlphaSum += p[3];
                            litZero += p[3] == 0;
                            litFull += p[3] == 255;
                            litMid += p[3] != 0 && p[3] != 255;
                        } else {
                            ++dark;
                            darkAlpha += p[3] != 0;
                        }
                    }
                }
                GVR_INFO("hud alpha probe: lit %u (alpha 0: %u, 255: %u, between: %u, mean %.1f); "
                         "dark %u (alpha non-zero: %u)",
                         lit, litZero, litFull, litMid,
                         lit ? static_cast<double>(litAlphaSum) / lit : 0.0, dark, darkAlpha);
                readback->Unmap(0, nullptr);
            }
            readback->Release();
        }
        backbuffer->Release();
    }

    // "Look at this" (Debug tab). Saves the 3D view (without the HUD when it
    // is split off) as a half-size BMP next to the DLL and notes it in the
    // log, so a problem seen in the headset can be examined afterwards.
    void SaveMark(ID3D12Resource* source, D3D12_RESOURCE_STATES sourceState) {
        if (!EnsureCopyObjects()) {
            return;
        }
        const D3D12_RESOURCE_DESC desc = source->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
        UINT64 total = 0;
        g_device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &total);

        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC bufferDesc{};
        bufferDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bufferDesc.Width = total;
        bufferDesc.Height = 1;
        bufferDesc.DepthOrArraySize = 1;
        bufferDesc.MipLevels = 1;
        bufferDesc.SampleDesc.Count = 1;
        bufferDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ID3D12Resource* readback = nullptr;
        if (FAILED(g_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &bufferDesc,
                                                     D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                     IID_PPV_ARGS(&readback)))) {
            return;
        }
        if (!BeginCopy()) {
            readback->Release();
            return;
        }
        D3D12_RESOURCE_BARRIER barrier =
            Transition(source, sourceState, D3D12_RESOURCE_STATE_COPY_SOURCE);
        list->ResourceBarrier(1, &barrier);
        D3D12_TEXTURE_COPY_LOCATION from{};
        from.pResource = source;
        from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        D3D12_TEXTURE_COPY_LOCATION to{};
        to.pResource = readback;
        to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        to.PlacedFootprint = footprint;
        list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
        barrier = Transition(source, D3D12_RESOURCE_STATE_COPY_SOURCE, sourceState);
        list->ResourceBarrier(1, &barrier);
        if (!CompleteReadback(readback)) return;

        void* mapped = nullptr;
        if (SUCCEEDED(readback->Map(0, nullptr, &mapped))) {
            SYSTEMTIME now;
            ::GetLocalTime(&now);
            wchar_t name[64];
            swprintf_s(name, L"forzavr_mark_%02u%02u%02u.bmp", now.wHour, now.wMinute, now.wSecond);
            const uint32_t width = static_cast<uint32_t>(desc.Width) / 2;
            const uint32_t height = desc.Height / 2;
            FILE* file = nullptr;
            if (_wfopen_s(&file, ModuleFile(name).c_str(), L"wb") == 0 && file != nullptr) {
                BITMAPFILEHEADER fileHeader{};
                BITMAPINFOHEADER info{};
                info.biSize = sizeof(info);
                info.biWidth = static_cast<LONG>(width);
                info.biHeight = -static_cast<LONG>(height);  // top-down
                info.biPlanes = 1;
                info.biBitCount = 32;
                fileHeader.bfType = 0x4D42;
                fileHeader.bfOffBits = sizeof(fileHeader) + sizeof(info);
                fileHeader.bfSize = fileHeader.bfOffBits + width * height * 4;
                std::fwrite(&fileHeader, sizeof(fileHeader), 1, file);
                std::fwrite(&info, sizeof(info), 1, file);
                std::vector<uint8_t> row(width * 4);
                for (uint32_t y = 0; y < height; ++y) {
                    const uint8_t* in = static_cast<const uint8_t*>(mapped) + footprint.Offset +
                                        static_cast<size_t>(y) * 2 * footprint.Footprint.RowPitch;
                    for (uint32_t x = 0; x < width; ++x) {
                        row[x * 4 + 0] = in[x * 8 + 2];  // RGBA -> BGRA
                        row[x * 4 + 1] = in[x * 8 + 1];
                        row[x * 4 + 2] = in[x * 8 + 0];
                        row[x * 4 + 3] = 255;
                    }
                    std::fwrite(row.data(), 1, row.size(), file);
                }
                std::fclose(file);
                GVR_INFO("MARK: saved %ls", name);
            }
            readback->Unmap(0, nullptr);
        }
        readback->Release();
    }

    void SaveMarkOfFrame(IDXGISwapChain* gameSwapChain, ID3D12Resource* splitScene) {
        if (splitScene != nullptr) {
            SaveMark(splitScene, D3D12_RESOURCE_STATE_COPY_DEST);
            return;
        }
        IDXGISwapChain3* swapChain3 = nullptr;
        ID3D12Resource* backbuffer = nullptr;
        if (FAILED(gameSwapChain->QueryInterface(IID_PPV_ARGS(&swapChain3)))) {
            return;
        }
        swapChain3->GetBuffer(swapChain3->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&backbuffer));
        swapChain3->Release();
        if (backbuffer != nullptr) {
            SaveMark(backbuffer, D3D12_RESOURCE_STATE_PRESENT);
            backbuffer->Release();
        }
    }

    // Desktop mirror: with the HUD split off, the backbuffer -- what the
    // desktop window shows -- holds only the HUD. This puts the 3D view back
    // into it. Only the left eye's frames are used (kept in a texture for the
    // frames in between), or the window would flicker between the two eyes.
    ID3D12Resource* mirrorTexture = nullptr;
    D3D12_RESOURCE_DESC mirrorDesc{};
    bool mirrorValid = false;

    void MirrorToDesktop(IDXGISwapChain* gameSwapChain, ID3D12Resource* scene, int eye) {
        IDXGISwapChain3* swapChain3 = nullptr;
        ID3D12Resource* backbuffer = nullptr;
        if (!EnsureCopyObjects() || FAILED(gameSwapChain->QueryInterface(IID_PPV_ARGS(&swapChain3)))) {
            return;
        }
        swapChain3->GetBuffer(swapChain3->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&backbuffer));
        swapChain3->Release();
        if (backbuffer == nullptr) {
            return;
        }
        const D3D12_RESOURCE_DESC desc = scene->GetDesc();
        if (mirrorTexture == nullptr || mirrorDesc.Width != desc.Width ||
            mirrorDesc.Height != desc.Height || mirrorDesc.Format != desc.Format) {
            mirrorTexture = nullptr;  // leaked on resize, like the other frame-sized textures
            mirrorValid = false;
            D3D12_HEAP_PROPERTIES heap{};
            heap.Type = D3D12_HEAP_TYPE_DEFAULT;
            if (SUCCEEDED(g_device->CreateCommittedResource(
                    &heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                    IID_PPV_ARGS(&mirrorTexture)))) {
                mirrorDesc = desc;
            }
        }
        ID3D12Resource* source = eye == 0 ? scene : (mirrorValid ? mirrorTexture : nullptr);
        if (mirrorTexture != nullptr && source != nullptr) {
            if (!BeginCopy()) {
                backbuffer->Release();
                return;
            }
            // The scene texture and the mirror both rest in COPY_DEST.
            D3D12_RESOURCE_BARRIER before[2] = {
                Transition(source, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE),
                Transition(backbuffer, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST)};
            list->ResourceBarrier(2, before);
            list->CopyResource(backbuffer, source);
            if (eye == 0) {
                list->CopyResource(mirrorTexture, scene);
                mirrorValid = true;
            }
            D3D12_RESOURCE_BARRIER after[2] = {
                Transition(source, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST),
                Transition(backbuffer, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT)};
            list->ResourceBarrier(2, after);
            if (!ExecuteCopy()) mirrorValid = false;
        }
        backbuffer->Release();
    }

    void Announce(int mode) {
        if (announced != mode) {
            announced = mode;
            GVR_INFO("head tracker: showing the game %s",
                     mode == 1 ? "as an immersive alternate-eye stereo view"
                               : "on a virtual screen");
        }
    }

    bool BeginAfwList() {
        if (!EnsureCopyObjects()) return false;
        const auto completed = fence->GetCompletedValue();
        if (completed == UINT64_MAX ||
            (completed < fenceValue &&
             (FAILED(fence->SetEventOnCompletion(fenceValue, fenceEvent)) ||
              ::WaitForSingleObject(fenceEvent, 5000) != WAIT_OBJECT_0))) {
            SetAfwStatus("GPU wait failed; AFW disabled");
            vr12::GetSettings().afwEnabled.store(false);
            return false;
        }
        if (FAILED(allocator->Reset()) || FAILED(list->Reset(allocator, nullptr))) {
            SetAfwStatus("command-list reset failed; AFW disabled");
            vr12::GetSettings().afwEnabled.store(false);
            return false;
        }
        return true;
    }

    bool WarpDlssEye(ID3D12Resource* scene, const EyeTarget& rendered) {
        afw::Inputs::Frame inputs;
        if (!g_afwInputs.Get(rendered.serial, g_queue, &inputs)) {
            SetAfwStatus("waiting for matching DLSS depth/motion guides");
            return false;
        }
        const auto& metadata = inputs.metadata;
        const auto desc = scene->GetDesc();
        if (!rendered.baseValid || !std::isfinite(rendered.nearPlane) ||
            !std::isfinite(rendered.farPlane) || rendered.nearPlane <= 0 ||
            rendered.farPlane <= rendered.nearPlane || metadata.outputX || metadata.outputY ||
            metadata.outputWidth != desc.Width || metadata.outputHeight != desc.Height) {
            SetAfwStatus("camera or guide/output dimensions do not match; using ordinary stereo");
            return false;
        }
        if (!afwPlugin.EnsureLoaded(g_device, g_queue)) {
            SetAfwStatus(afwPlugin.StatusText());
            return false;
        }
        if (!BeginAfwList()) return false;
        // Prepare may retire old input resources; the prior consumer must be done.
        const bool prepared = afwPlugin.Prepare(g_device, static_cast<UINT>(desc.Width),
            desc.Height, desc.Format, metadata.renderWidth, metadata.renderHeight);
        if (!prepared) {
            list->Close();
            SetAfwStatus(afwPlugin.StatusText());
            return false;
        }
        AfwPlugin::Frame frame;
        frame.eye = rendered.eye;
        frame.scene = scene;
        frame.depth = inputs.depth.Get();
        frame.velocity = inputs.motion.Get();
        frame.renderWidth = metadata.renderWidth;
        frame.renderHeight = metadata.renderHeight;
        frame.depthX = metadata.depthX;
        frame.depthY = metadata.depthY;
        frame.motionScaleX = inputs.layout.motionScaleX;
        frame.motionScaleY = inputs.layout.motionScaleY;
        frame.listIndex = static_cast<int>(rendered.serial % 3);
        const float units = rendered.unitsPerMetre;
        if (!std::isfinite(units) || units <= 0) {
            list->Close();
            SetAfwStatus("invalid camera scale; using ordinary stereo");
            return false;
        }
        const float* position = rendered.base + 12;
        bool originChanged = !afwOriginSet;
        for (int axis = 0; axis < 3; ++axis)
            originChanged |= std::fabs(position[axis] - afwOrigin[axis]) > 4000.0f * units;
        if (originChanged) {
            std::memcpy(afwOrigin, position, sizeof(afwOrigin));
            afwOriginSet = true;
        }
        frame.reset = metadata.reset || originChanged || rendered.serial != afwLastSerial + 1 ||
            rendered.eye == afwLastEye || afwContext != metadata.context ||
            afwRenderWidth != metadata.renderWidth || afwRenderHeight != metadata.renderHeight ||
            afwOutputWidth != metadata.outputWidth || afwOutputHeight != metadata.outputHeight ||
            afwFlags != metadata.initFlags || afwOriginGeneration != rendered.originGeneration ||
            afwUnits != units || afwTanH != rendered.tanHalfHorizontal ||
            afwTanV != rendered.tanHalfVertical || afwSeat.x != rendered.seat.x ||
            afwSeat.y != rendered.seat.y || afwSeat.z != rendered.seat.z ||
            afwMotionScaleX != frame.motionScaleX || afwMotionScaleY != frame.motionScaleY;
        // afw_mode in the INI (1 other eye, 2 previous frame, 3 combined).
        frame.mode = std::clamp(vr12::GetSettings().afwMode.load(),
                                static_cast<int>(afwabi::kModeAlternateEye),
                                static_cast<int>(afwabi::kModeCombined));
        if (frame.mode != afwLastMode) {
            GVR_INFO("AFW: mode %d", frame.mode);
            frame.reset = true;
        }
        auto src = rendered.recentred;
        auto dest = rendered.otherRecentred;
        for (auto* pose : {&src, &dest}) {
            pose->position.x += rendered.seat.x;
            pose->position.y += rendered.seat.y;
            pose->position.z += rendered.seat.z;
        }
        AfwPlugin::FillCamera(&frame.camera, rendered.base, afwOrigin, units, src, dest,
            rendered.tanHalfHorizontal, rendered.tanHalfVertical,
            rendered.nearPlane, rendered.farPlane);
        if (!afwPlugin.RecordInputs(g_device, list, frame)) {
            list->Close();
            SetAfwStatus("AFW depth preparation failed; using ordinary stereo");
            return false;
        }
        // Prepare restoration before submitting anything. A failed reset/close
        // cannot strand the game's scene in a shader-resource state.
        HRESULT restoreHr = S_OK;
        if (!afwRestoreAllocator) {
            restoreHr = g_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                IID_PPV_ARGS(&afwRestoreAllocator));
            if (SUCCEEDED(restoreHr)) {
                restoreHr = g_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                    afwRestoreAllocator.Get(), nullptr, IID_PPV_ARGS(&afwRestoreList));
                if (SUCCEEDED(restoreHr)) restoreHr = afwRestoreList->Close();
            }
        }
        if (SUCCEEDED(restoreHr))
            restoreHr = afwRestoreAllocator->Reset();
        if (SUCCEEDED(restoreHr))
            restoreHr = afwRestoreList->Reset(afwRestoreAllocator.Get(), nullptr);
        if (SUCCEEDED(restoreHr)) {
            afwPlugin.RecordRestore(afwRestoreList.Get(), frame);
            restoreHr = afwRestoreList->Close();
        }
        const HRESULT inputsHr = list->Close();
        if (FAILED(restoreHr) || FAILED(inputsHr)) {
            SetAfwStatus("command preparation failed; restart required");
            g_afwFatal.store(true);
            vr12::GetSettings().afwEnabled.store(false);
            return false;
        }
        ID3D12CommandList* inputsList[] = {list};
        g_queue->ExecuteCommandLists(1, inputsList);
        auto* output = afwPlugin.Evaluate(frame);
        ID3D12CommandList* restoreList[] = {afwRestoreList.Get()};
        g_queue->ExecuteCommandLists(1, restoreList);
        if (FAILED(g_queue->Signal(fence, ++fenceValue))) {
            SetAfwStatus("queue signal failed; restart required");
            g_afwFatal.store(true);
            vr12::GetSettings().afwEnabled.store(false);
            return false;
        }
        constexpr auto rest = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
                              D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        if (!output || !CopyTexture(output, rest, chains[rendered.eye ^ 1])) {
            SetAfwStatus(output ? "AFW output copy failed; using ordinary stereo"
                                : afwPlugin.StatusText());
            return false;
        }
        afwLastSerial = rendered.serial;
        afwLastEye = rendered.eye;
        afwLastMode = frame.mode;
        afwContext = metadata.context;
        afwRenderWidth = metadata.renderWidth;
        afwRenderHeight = metadata.renderHeight;
        afwOutputWidth = metadata.outputWidth;
        afwOutputHeight = metadata.outputHeight;
        afwFlags = metadata.initFlags;
        afwOriginGeneration = rendered.originGeneration;
        afwUnits = units;
        afwTanH = rendered.tanHalfHorizontal;
        afwTanV = rendered.tanHalfVertical;
        afwSeat = rendered.seat;
        afwMotionScaleX = frame.motionScaleX;
        afwMotionScaleY = frame.motionScaleY;
        SetAfwStatus("active (DLSS guides, PureDark AFW)");
        return true;
    }

    // False leaves the frame open for the second source render of a fresh pair.
    bool Submit(IDXGISwapChain* gameSwapChain) {
        XrCompositionLayerProjectionView views[2] = {{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
                                                     {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
        XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
        XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD};
        XrCompositionLayerQuad overlayQuad{XR_TYPE_COMPOSITION_LAYER_QUAD};
        XrCompositionLayerQuad optiQuad{XR_TYPE_COMPOSITION_LAYER_QUAD};
        XrCompositionLayerQuad backdropLayer{XR_TYPE_COMPOSITION_LAYER_QUAD};
        const XrCompositionLayerBaseHeader* layers[5] = {};
        uint32_t layerCount = 0;

        // Non-null when the game's HUD pass was intercepted this frame: the
        // scene is in this texture and the backbuffer holds only the HUD.
        bool fullScreenUi = false;
        ID3D12Resource* splitScene =
            static_cast<ID3D12Resource*>(hooks12::TakeSplitSceneTexture(&fullScreenUi));
        ID3D12Resource* hudLayer = static_cast<ID3D12Resource*>(hooks12::TakeHudTexture());
        if (splitScene == nullptr && hudLayer != nullptr) {
            splitScene = SceneFromBackbuffer(gameSwapChain);
            if (splitScene == nullptr) hudLayer = nullptr;
        } else {
            hudLayer = nullptr;
        }
        static bool probeKeyDown = false;
        const bool probeKey =
            vr12::GetSettings().devKeys.load() && (::GetAsyncKeyState(VK_F11) & 0x8000) != 0;
        if (splitScene != nullptr && probeKey && !probeKeyDown) {
            ProbeHudAlpha(gameSwapChain);
        }
        probeKeyDown = probeKey;

        if (g_markRequested.exchange(false)) {
            SaveMarkOfFrame(gameSwapChain, splitScene);
            hooks12::RequestHudSurvey();  // the frame's draw structure, for the log
        }

        const bool immersive = g_immersive.load();
        if (immersive != wasImmersive) {
            wasImmersive = immersive;
            hudPanelFreshMs = -1.0;
            eyeImages[0].valid = eyeImages[1].valid = false;
        }
        const bool mono = vr12::GetSettings().renderMode.load() == 1;
        if (mono != wasMono) {
            wasMono = mono;
            eyeImages[0].valid = eyeImages[1].valid = false;
            GVR_INFO("render mode: %s", mono ? "mono" : "alternate eye");
        }
        g_monoActive.store(mono);
        if ((!immersive || !frameState.shouldRender) &&
            vr12::GetSettings().afwEnabled.load()) {
            SetAfwStatus("paused (menus or headset idle)");
        }
        const bool wantPairs = ofxr.Loaded() && immersive && !mono &&
                               frameState.shouldRender && !fullScreenUi &&
                               !ui12::CenterPromptActive() && !vr12::GetSettings().devKeys.load();
        if (pairMode != wantPairs) {
            if (!ResetPair("render/UI mode changed")) {
                CancelFrame("could not change pair mode");
                return true;
            }
            pairMode = wantPairs;
        }
        if (!ofxr.Enable(wantPairs)) {
            running = false;
            CancelFrame("bridge control failed");
            return true;
        }

        // The backdrop goes first, so everything else is drawn over it. It is
        // only needed where the picture does not fill the view: behind the
        // virtual screen, or round a 3D view narrower than the headset's.
        // Black needs no layer: empty space is black already.
        const unsigned backdropWanted =
            vr12::GetSettings().mixedReality.load()
                ? vr12::GetSettings().backgroundColour.load() & 0xFFFFFF
                : 0;
        const bool viewFilled = immersive && vr12::GetSettings().fovScale.load() >= 0.999f;
        if (frameState.shouldRender && backdropWanted != 0 && !viewFilled &&
            EnsureBackdrop(backdropWanted)) {
            // A very large quad fixed in front of the head, not a projection
            // layer: round 36 used a 16x16 projection layer, and the runtime
            // (Virtual Desktop) then composited the whole frame at that
            // layer's resolution -- everything turned to blocks. A quad is
            // composited at the display's resolution whatever its texture.
            backdropLayer.space = viewSpace;
            backdropLayer.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
            backdropLayer.subImage.swapchain = backdrop;
            backdropLayer.subImage.imageRect.extent = {16, 16};
            backdropLayer.pose.orientation.w = 1.0f;
            backdropLayer.pose.position = {0.0f, 0.0f, -20.0f};
            backdropLayer.size = {400.0f, 400.0f};  // +/- 84 degrees at 20 m
            layers[layerCount++] =
                reinterpret_cast<const XrCompositionLayerBaseHeader*>(&backdropLayer);
        }

        int mirrorEye = 0;
        if (!frameState.shouldRender) {
            // Nothing to show.
        } else if (immersive) {
            // File the frame the game just finished under the eye it was
            // rendered for.
            EyeTarget rendered;
            bool have = false;
            {
                std::lock_guard<std::mutex> lock(g_poseMutex);
                have = g_appliedPending;
                g_appliedPending = false;
                rendered = g_applied;
            }
            if (pairMode) {
                const auto& settings = vr12::GetSettings();
                have = have && rendered.source == g_presentSerial &&
                       rendered.geometry.generation == g_geometryGeneration.load() &&
                       rendered.fovScale == settings.fovScale.load() &&
                       rendered.geometry.worldScale == settings.unitsPerMetre.load() &&
                       rendered.geometry.seat == std::array<float, 3>{
                           settings.seatX.load(), settings.seatY.load(), settings.seatZ.load()} &&
                       rendered.renderMode == settings.renderMode.load();
            }
            const int target = mono ? kLeft : rendered.eye;
            const bool copied =
                have && (splitScene != nullptr
                             ? CopyTexture(splitScene, D3D12_RESOURCE_STATE_COPY_DEST,
                                           chains[target], pairMode)
                             : CopyBackbuffer(gameSwapChain, chains[target], pairMode));
            bool pairComplete = false;
            if (pairMode) {
                AfrPair::Result paired = AfrPair::Result::Invalid;
                if (copied) {
                    PairEye frame;
                    frame.source = rendered.source;
                    frame.eye = rendered.eye;
                    frame.geometry = rendered.geometry;
                    frame.geometry.width = chains[target].width;
                    frame.geometry.height = chains[target].height;
                    frame.geometry.format = chains[target].format;
                    frame.geometry.tanHorizontal = rendered.tanHalfHorizontal;
                    frame.geometry.tanVertical = rendered.tanHalfVertical;
                    frame.pose = rendered.raw;
                    frame.fov = rendered.fov;
                    frame.otherFov = rendered.otherFov;
                    paired = pair.Push(frame);
                }
                if (paired == AfrPair::Result::Invalid) {
                    ResetPair("missing, changed or out-of-order source render");
                } else if (paired == AfrPair::Result::Complete) {
                    pairComplete = ReleasePairImages();
                    if (!pairComplete) ResetPair("could not release complete pair");
                }
            }
            if (copied && mono) {
                for (int eye = 0; eye < 2; ++eye) {
                    EyeImage& image = eyeImages[eye];
                    image.valid = true;
                    image.pose = rendered.raw;
                    image.tanHalfHorizontal = rendered.tanHalfHorizontal;
                    image.tanHalfVertical = rendered.tanHalfVertical;
                    image.fov = eye == 0 ? rendered.fov : rendered.otherFov;
                }
            } else if (copied && (!pairMode || pair.Pending() || pairComplete)) {
                EyeImage& image = eyeImages[rendered.eye];
                image.valid = true;
                image.pose = rendered.raw;
                image.tanHalfHorizontal = rendered.tanHalfHorizontal;
                image.tanHalfVertical = rendered.tanHalfVertical;
                image.fov = rendered.fov;
            }
            // AFW fills the stale eye; OFXR AER needs plain alternate eyes, so
            // the two never run together (pairMode only exists in ofxr_aer).
            if (!pairMode && afw::SupportedGame(vr12::CurrentGame().steamAppId) &&
                vr12::GetSettings().afwEnabled.load()) {
                // Forza skips its HUD draws on some race frames: the
                // backbuffer then holds the scene alone, so AFW warps a copy
                // of it instead of skipping the frame (a skipped frame left
                // the other eye one frame stale and reset AFW's history).
                ID3D12Resource* afwScene = nullptr;
                if (!mono && copied && !fullScreenUi) {
                    afwScene = splitScene != nullptr ? splitScene
                                                     : SceneFromBackbuffer(gameSwapChain);
                }
                if (afwScene != nullptr && WarpDlssEye(afwScene, rendered)) {
                    auto& other = eyeImages[rendered.eye ^ 1];
                    other.valid = true;
                    other.pose = rendered.otherRaw;
                    other.fov = rendered.otherFov;
                    other.tanHalfHorizontal = rendered.tanHalfHorizontal;
                    other.tanHalfVertical = rendered.tanHalfVertical;
                } else if (mono || fullScreenUi || (copied && afwScene == nullptr)) {
                    SetAfwStatus("requires alternate-eye racing with a separate scene/HUD");
                } else if (!copied) {
                    SetAfwStatus("waiting for a rendered eye");
                }
            } else {
                if (!g_afwFatal.load()) SetAfwStatus("disabled");
            }
            if (pairMode && pair.Pending()) {
                if (splitScene != nullptr && vr12::GetSettings().mirrorDesktop.load()) {
                    MirrorToDesktop(gameSwapChain, splitScene, rendered.eye);
                }
                return false;
            }
            if (eyeImages[0].valid && eyeImages[1].valid) {
                for (int eye = 0; eye < 2; ++eye) {
                    const EyeImage& image = eyeImages[eye];
                    XrCompositionLayerProjectionView& view = views[eye];
                    const Chain& source = chains[mono ? kLeft : eye];
                    view.pose = image.pose;
                    // The game rendered a symmetric frustum (its camera has
                    // no lens shift), but the eye's real one is not. Submit
                    // the eye's own field of view and the part of the picture
                    // that covers it, not the whole picture with a symmetric
                    // field of view: SteamVR ignores the submitted field of
                    // view and stretches the image over the eye's own, which
                    // pushed the two eyes' pictures apart sideways.
                    view.fov = image.fov;
                    const float width = static_cast<float>(source.width);
                    const float height = static_cast<float>(source.height);
                    const monoview::SubRect cut = monoview::EyeSubRect(
                        image.fov, image.tanHalfHorizontal, image.tanHalfVertical);
                    const float left = cut.left;
                    const float right = cut.right;
                    const float top = cut.top;
                    const float bottom = cut.bottom;
                    XrRect2Di& rect = view.subImage.imageRect;
                    rect.offset.x = std::clamp(static_cast<int32_t>(std::lround(left * width)), 0,
                                               static_cast<int32_t>(source.width) - 1);
                    rect.offset.y = std::clamp(static_cast<int32_t>(std::lround(top * height)), 0,
                                               static_cast<int32_t>(source.height) - 1);
                    rect.extent.width =
                        std::clamp(static_cast<int32_t>(std::lround((right - left) * width)), 1,
                                   static_cast<int32_t>(source.width) - rect.offset.x);
                    rect.extent.height =
                        std::clamp(static_cast<int32_t>(std::lround((bottom - top) * height)), 1,
                                   static_cast<int32_t>(source.height) - rect.offset.y);
                    view.subImage.swapchain = source.handle;
                }
                projection.space = localSpace;
                projection.viewCount = 2;
                projection.views = views;
                layers[layerCount++] =
                    reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection);
                Announce(1);

                // The HUD (and the settings overlay, which is drawn into the
                // same backbuffer) on a panel fixed in the cockpit.
                const vr12::Settings& settings = vr12::GetSettings();
                // Three kinds of 2D picture, each with its own place:
                //  - the race HUD: the user's HUD panel settings, or hidden;
                //  - full-screen game UI such as the pause menu: always
                //    shown, where the menu screen goes;
                //  - the mod's own overlay: likewise (further down).
                const int hudMode = settings.hudMode.load();
                const bool showPanel = fullScreenUi || hudMode == 1;
                const bool freshHud = splitScene != nullptr && showPanel &&
                                      (hudLayer != nullptr
                                           ? RenderHudLayer(hudLayer, chains[kHud])
                                           : RenderHud(gameSwapChain, chains[kHud]));
                const double nowMs = NowMs();
                if (freshHud) {
                    hudPanelFreshMs = nowMs;
                    hudPanelFullScreen = fullScreenUi;
                } else if (!showPanel) {
                    hudPanelFreshMs = -1.0;
                }
                // No HUD this frame: resubmit the panel's last released image
                // (no acquire), briefly, so the layer set stays the same.
                const bool heldHud = !freshHud && showPanel && hudPanelFreshMs >= 0.0 &&
                                     hudPanelFullScreen == fullScreenUi &&
                                     nowMs - hudPanelFreshMs <= kHudPanelHoldMs;
                // HUD panel accounting: a second with a dropped panel is
                // logged (bounded), to pin down any remaining HUD flicker.
                {
                    static unsigned fresh = 0, held = 0, dropped = 0;
                    static double since = nowMs;
                    static int budget = 120;
                    fresh += freshHud ? 1u : 0u;
                    held += heldHud ? 1u : 0u;
                    dropped += (showPanel && !freshHud && !heldHud) ? 1u : 0u;
                    static int why = 40;
                    if (showPanel && !freshHud && !heldHud && why > 0) {
                        --why;
                        GVR_INFO("HUD panel dropped: split %d, hud layer %d, full-screen %d/%d, "
                                 "last fresh %.0f ms ago",
                                 splitScene != nullptr, hudLayer != nullptr, fullScreenUi,
                                 hudPanelFullScreen,
                                 hudPanelFreshMs >= 0.0 ? nowMs - hudPanelFreshMs : -1.0);
                    }
                    if (nowMs - since >= 1000.0) {
                        if (dropped > 0 && budget > 0) {
                            --budget;
                            GVR_INFO("HUD panel: %u fresh, %u held, %u dropped in %.0f ms",
                                     fresh, held, dropped, nowMs - since);
                        }
                        fresh = held = dropped = 0;
                        since = nowMs;
                    }
                }
                if (freshHud || heldHud) {
                    using namespace xrmath;
                    const Chain& chain = chains[kHud];
                    const float width =
                        fullScreenUi ? settings.screenWidth.load() : settings.hudWidth.load();
                    const float distance = fullScreenUi ? settings.screenDistance.load()
                                                        : settings.hudDistance.load();
                    const float height = fullScreenUi ? 0.0f : settings.hudHeight.load();
                    // Premultiplied colour, alpha from hud_alpha_pass.
                    quad.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
                    quad.space = localSpace;
                    quad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
                    quad.subImage.swapchain = chain.handle;
                    quad.subImage.imageRect.extent = {static_cast<int32_t>(chain.width),
                                                      static_cast<int32_t>(chain.height)};
                    quad.size = {width, width * static_cast<float>(chain.height) /
                                            static_cast<float>(chain.width)};
                    {
                        std::lock_guard<std::mutex> lock(g_poseMutex);
                        const Vec3 offset =
                            Rotate(g_recenterRotation, Vec3{0.0f, height, -distance});
                        quad.pose.orientation = g_recenterRotation;
                        quad.pose.position = XrVector3f{g_recenterPosition.x + offset.x,
                                                        g_recenterPosition.y + offset.y,
                                                        g_recenterPosition.z + offset.z};
                    }
                    layers[layerCount++] =
                        reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quad);
                }

                // The settings overlay, from its own texture (ImGui writes
                // proper premultiplied alpha, so a plain copy will do).
                ID3D12Resource* overlay = ui12::OverlayTexture();
                if (overlay != nullptr &&
                    CopyTexture(overlay, D3D12_RESOURCE_STATE_RENDER_TARGET, chains[kOverlay])) {
                    using namespace xrmath;
                    const Chain& chain = chains[kOverlay];
                    const float width = settings.screenWidth.load();
                    overlayQuad.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
                    overlayQuad.space = localSpace;
                    overlayQuad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
                    overlayQuad.subImage.swapchain = chain.handle;
                    overlayQuad.subImage.imageRect.extent = {static_cast<int32_t>(chain.width),
                                                             static_cast<int32_t>(chain.height)};
                    overlayQuad.size = {width, width * static_cast<float>(chain.height) /
                                                   static_cast<float>(chain.width)};
                    {
                        std::lock_guard<std::mutex> lock(g_poseMutex);
                        // A touch nearer than the menu screen, so it is in front of it.
                        const Vec3 offset =
                            Rotate(g_recenterRotation,
                                   Vec3{0.0f, 0.0f, -settings.screenDistance.load() * 0.95f});
                        overlayQuad.pose.orientation = g_recenterRotation;
                        overlayQuad.pose.position = XrVector3f{g_recenterPosition.x + offset.x,
                                                               g_recenterPosition.y + offset.y,
                                                               g_recenterPosition.z + offset.z};
                    }
                    if (ui12::CenterPromptActive()) {
                        overlayQuad.space = viewSpace;
                        overlayQuad.pose = {{0, 0, 0, 1}, {0, 0, -2.0f}};
                        overlayQuad.size = {2.8f, 2.8f * static_cast<float>(chain.height) /
                                                       static_cast<float>(chain.width)};
                    }
                    layers[layerCount++] =
                        reinterpret_cast<const XrCompositionLayerBaseHeader*>(&overlayQuad);
                }
            }
            mirrorEye = mono ? kLeft : rendered.eye;
        } else if (CopyBackbuffer(gameSwapChain, chains[kScreen])) {
            using namespace xrmath;
            const Chain& chain = chains[kScreen];
            quad.space = localSpace;
            quad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
            quad.subImage.swapchain = chain.handle;
            quad.subImage.imageRect.extent = {static_cast<int32_t>(chain.width),
                                              static_cast<int32_t>(chain.height)};
            const float screenWidth = vr12::GetSettings().screenWidth.load();
            const float screenDistance = vr12::GetSettings().screenDistance.load();
            quad.size = {screenWidth, screenWidth * static_cast<float>(chain.height) /
                                          static_cast<float>(chain.width)};
            {
                // Straight ahead of where the head was at the last recentre.
                std::lock_guard<std::mutex> lock(g_poseMutex);
                const Vec3 ahead =
                    Rotate(g_recenterRotation, Vec3{0.0f, 0.0f, -screenDistance});
                quad.pose.orientation = g_recenterRotation;
                quad.pose.position = XrVector3f{g_recenterPosition.x + ahead.x,
                                                g_recenterPosition.y + ahead.y,
                                                g_recenterPosition.z + ahead.z};
            }
            layers[layerCount++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quad);
            Announce(0);
        }

        ID3D12Resource* optiTexture = nullptr;  // no OptiScaler menu in this mod
        if (frameState.shouldRender && optiTexture != nullptr &&
            CopyTexture(optiTexture, D3D12_RESOURCE_STATE_COPY_SOURCE, chains[kOptiScaler])) {
            // CopyTexture waits for the preceding copy before recording this one.
            // Keep its source alive until that wait on the next successful copy.
            optiOverlayInFlight = optiTexture;
            const Chain& chain = chains[kOptiScaler];
            optiQuad.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            optiQuad.space = localSpace;
            optiQuad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
            optiQuad.subImage.swapchain = chain.handle;
            optiQuad.subImage.imageRect.extent = {static_cast<int32_t>(chain.width),
                                                  static_cast<int32_t>(chain.height)};
            const float width = vr12::GetSettings().screenWidth.load();
            const float distance = vr12::GetSettings().screenDistance.load() * 0.95f;
            optiQuad.size = {width, width * static_cast<float>(chain.height) /
                                            static_cast<float>(chain.width)};
            {
                std::lock_guard<std::mutex> lock(g_poseMutex);
                const auto offset = xrmath::Rotate(g_recenterRotation,
                                                   xrmath::Vec3{0.0f, 0.0f, -distance});
                optiQuad.pose.orientation = g_recenterRotation;
                optiQuad.pose.position = {g_recenterPosition.x + offset.x,
                                         g_recenterPosition.y + offset.y,
                                         g_recenterPosition.z + offset.z};
            }
            layers[layerCount++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&optiQuad);
        }

        // Desktop mirror. Last, because everything above reads the HUD out of
        // the backbuffer; and outside the branches above, because the runtime
        // stops asking for frames when the headset is taken off (round 32:
        // the window stayed black for exactly that reason) while the HUD is
        // still being split out of the picture.
        if (splitScene != nullptr && vr12::GetSettings().mirrorDesktop.load()) {
            MirrorToDesktop(gameSwapChain, splitScene, mirrorEye);
        }

        XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};
        end.displayTime = frameState.predictedDisplayTime;
        end.environmentBlendMode = blendMode;
        end.layerCount = layerCount;
        end.layers = layers;
        const XrResult result = xrEndFrame(session, &end);
        frameBegun = false;
        ++endFrames;
        if (XR_FAILED(result)) ++endFailures;
        if (!frameState.shouldRender) ++notRendered;
        if (layerCount == 0) ++emptyEnds;
        for (uint32_t i = 0; i < layerCount; ++i) {
            if (layers[i]->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION) ++projectionLayers;
            else if (layers[i]->type == XR_TYPE_COMPOSITION_LAYER_QUAD) ++quadLayers;
        }
        if (XR_FAILED(result)) {
            static ULONGLONG lastLogged = 0;
            const ULONGLONG now = ::GetTickCount64();
            if (now - lastLogged > 5000) {
                lastLogged = now;
                char name[XR_MAX_RESULT_STRING_SIZE];
                GVR_ERROR("head tracker: xrEndFrame failed: %s", ResultName(instance, result, name));
            }
            ResetPair("xrEndFrame failed");
            lost = true;
        }
        if (XR_SUCCEEDED(result) && pairMode && layerCount > 0 &&
            eyeImages[0].valid && eyeImages[1].valid) {
            ++pairSubmissions;
            const double submittedAt = NowMs();
            if (lastPairSubmit > 0) pairMs = Smooth(pairMs, submittedAt - lastPairSubmit);
            lastPairSubmit = submittedAt;
        }
        return true;
    }

    bool DestroySwapchain(Chain& chain) {
        if (chain.acquired && !ReleaseImage(chain)) {
            GVR_ERROR("head tracker: refusing destruction of an acquired swapchain; restart required");
            return false;
        }
        if (chain.handle != XR_NULL_HANDLE) {
            XR_CHECK(instance, xrDestroySwapchain(chain.handle));
        }
        chain.handle = XR_NULL_HANDLE;
        chain.images.clear();
        chain.failed = false;
        chain.acquired = chain.waited = false;
        return true;
    }

    void Destroy() {
        afwLastSerial = 0;
        afwLastEye = -1;
        StopDiagnostics();
        if (!WaitGpu()) {
            restartRequired = true;
            lost = false;
            return;
        }
        CancelFrame("session teardown");
        for (auto* readback : retainedReadbacks) readback->Release();
        retainedReadbacks.clear();
        for (Chain& chain : chains) {
            if (!DestroySwapchain(chain)) {
                restartRequired = true;
                running = false;
                lost = false;
                return;
            }
        }
        if (backdrop != XR_NULL_HANDLE) {
            if (!ReleaseBackdrop() || XR_FAILED(xrDestroySwapchain(backdrop))) {
                GVR_ERROR("head tracker: backdrop cleanup failed; restart required");
                running = false;
                restartRequired = true;
                lost = false;
                return;
            }
            backdrop = XR_NULL_HANDLE;
            backdropReady = false;
        }
        if (viewSpace != XR_NULL_HANDLE) xrDestroySpace(viewSpace);
        if (localSpace != XR_NULL_HANDLE) xrDestroySpace(localSpace);
        if (session != XR_NULL_HANDLE) xrDestroySession(session);
        viewSpace = localSpace = XR_NULL_HANDLE;
        session = XR_NULL_HANDLE;
        restartRequired = false;
        running = false;
        lost = false;
        frameBegun = false;
        pair.Reset();
        pairMode = false;
        nextEye = 0;
        lastPairSubmit = 0;
        pairMs = 0;
        eyeImages[0].valid = eyeImages[1].valid = false;
        announced = -1;
    }
};

Tracker g_tracker;

DWORD WINAPI TrackerThread(LPVOID) {
    {
        std::lock_guard<std::mutex> lock(g_sessionMutex);
        if (!g_tracker.CreateInstance()) {
            GVR_WARN("head tracker: no usable OpenXR runtime; VR disabled");
            return 1;
        }
    }

    bool announcedWaiting = false;
    while (!g_stop.load()) {
        DWORD sleepMs = 50;
        {
            std::lock_guard<std::mutex> lock(g_sessionMutex);
            if (g_tracker.session == XR_NULL_HANDLE) {
                bool retry = false;
                if (!g_tracker.CreateSession(&retry)) {
                    g_tracker.Destroy();
                    if (!retry) {
                        GVR_WARN("head tracker: session creation failed; VR disabled");
                        return 1;
                    }
                    if (!announcedWaiting) {
                        GVR_INFO("head tracker: no headset available yet; retrying every %lu s",
                                 kRetryMs / 1000);
                        announcedWaiting = true;
                    }
                    sleepMs = kRetryMs;
                }
            }
            if (g_tracker.session != XR_NULL_HANDLE) {
                g_tracker.PollEvents();
                if (g_tracker.lost) {
                    GVR_WARN("head tracker: session lost; recreating");
                    g_tracker.Destroy();
                    sleepMs = kRetryMs;
                }
            }
        }
        ::Sleep(sleepMs);
    }
    return 0;
}

}  // namespace

void StartHeadTracker(ID3D12Device* device, ID3D12CommandQueue* queue) {
    if (device == nullptr || queue == nullptr || g_started.exchange(true)) {
        return;
    }
    // The first tracked pose recentres, unless the user has turned that off.
    g_recenterRequested.store(vr12::GetSettings().recentreOnStart.load());
    if (!vr12::GetSettings().recentreOnStart.load()) {
        RecenterOrigin origin;
        if (LoadRecenterOrigin(ModuleFile(kRecenterOriginFile), &origin)) {
            std::lock_guard<std::mutex> lock(g_poseMutex);
            g_recenterRotation = {0.0f, origin.rotationY, 0.0f, origin.rotationW};
            g_recenterPosition = {origin.x, origin.y, origin.z};
        }
    }
    // Held for the life of the process: the session is bound to them.
    device->AddRef();
    queue->AddRef();
    g_device = device;
    g_queue = queue;
    if (afw::SupportedGame(vr12::CurrentGame().steamAppId))
        guides::SetGuideConsumer(CaptureAfwGuides);

    HANDLE thread = ::CreateThread(nullptr, 0, &TrackerThread, nullptr, 0, nullptr);
    if (thread != nullptr) {
        ::CloseHandle(thread);
    }
}

void StopHeadTracker() {
    // Only a flag: this runs from DllMain at process exit, where joining a
    // thread or calling into the runtime is not safe.
    g_stop.store(true);
}

void OnPresented(double blockedMs, unsigned syncInterval) {
    std::lock_guard<std::mutex> lock(g_presentTimingMutex);
    g_presentTiming.total += blockedMs;
    g_presentTiming.worst = (std::max)(g_presentTiming.worst, blockedMs);
    ++g_presentTiming.calls;
    if (blockedMs > 2.0) ++g_presentTiming.slow;
    g_presentTiming.sync = syncInterval;
}

void OnPresent(IDXGISwapChain* swapChain) {
    if (swapChain == nullptr) {
        return;
    }
    static double lastEntry = 0.0;
    static double lastExit = 0.0;
    static float recent[120] = {};
    static int recentIndex = 0;

    const double entry = NowMs();
    {
        std::lock_guard<std::mutex> lock(g_poseMutex);
        ++g_presentSerial;
    }
    double afterSubmit = entry;
    bool running = false;
    {
        std::lock_guard<std::mutex> lock(g_sessionMutex);
        if (g_tracker.ofxr.Loaded()) {
            OfxrSnapshot before;
            if (!g_tracker.ofxr.ReadSnapshot(&before)) {
                g_tracker.running = false;
                g_tracker.CancelFrame("bridge preflight failed");
            }
        }
        running = g_tracker.running;
        if (running) {
            if (g_tracker.frameBegun) {
                g_tracker.Submit(swapChain);
            }
            afterSubmit = NowMs();
            if (g_tracker.running && !g_tracker.lost) {
                if (!g_tracker.frameBegun) {
                    g_tracker.WaitAndBegin();
                } else if (!g_tracker.RefreshViews()) {
                    g_tracker.CancelFrame("second-eye tracking unavailable");
                }
            }
        }
        OfxrSnapshot snapshot;
        bool snapshotRead = false;
        if (g_tracker.ofxr.Loaded()) {
            snapshotRead = g_tracker.ofxr.ReadSnapshot(&snapshot);
            if (!snapshotRead) {
                g_tracker.running = false;
                g_tracker.CancelFrame("bridge snapshot failed");
            }
        }
        g_tracker.RecordDiagnostics(entry, afterSubmit, NowMs());
        std::lock_guard<std::mutex> statsLock(g_statsMutex);
        g_stats.ofxrStatus = g_tracker.ofxr.StatusText();
        g_stats.ofxrPairing = g_tracker.pairMode && g_tracker.running;
        g_stats.ofxrPairs = g_tracker.pairSubmissions;
        g_stats.ofxrResets = g_tracker.pairResets;
        g_stats.pairMs = g_tracker.pairMs;
        g_stats.ofxrReady = snapshotRead && snapshot.ready != 0;
        g_stats.ofxrPending = snapshotRead && snapshot.pending != 0;
        running = g_tracker.running;
    }
    const double exit = NowMs();

    DXGI_SWAP_CHAIN_DESC desc{};
    swapChain->GetDesc(&desc);
    std::lock_guard<std::mutex> lock(g_statsMutex);
    if (!running) {
        g_headsetActive.store(false);
    }
    g_stats.sessionRunning = running && g_headsetActive.load();
    g_stats.immersive = g_immersive.load();
    g_stats.mono = g_monoActive.load();
    g_stats.width = desc.BufferDesc.Width;
    g_stats.height = desc.BufferDesc.Height;
    if (lastEntry > 0.0) {
        const double frame = entry - lastEntry;
        g_stats.frameMs = Smooth(g_stats.frameMs, frame);
        g_stats.gameMs = Smooth(g_stats.gameMs, entry - lastExit);
        g_stats.submitMs = Smooth(g_stats.submitMs, afterSubmit - entry);
        g_stats.waitMs = Smooth(g_stats.waitMs, exit - afterSubmit);
        recent[recentIndex] = static_cast<float>(frame);
        recentIndex = (recentIndex + 1) % 120;
        float worst = 0.0f;
        for (const float value : recent) {
            worst = (std::max)(worst, value);
        }
        g_stats.worstFrameMs = worst;
    }
    lastEntry = entry;
    lastExit = exit;
}

Stats GetStats() {
    std::lock_guard<std::mutex> lock(g_statsMutex);
    return g_stats;
}

bool SetSeatFromHead() {
    vr12::Settings& settings = vr12::GetSettings();
    {
        std::lock_guard<std::mutex> lock(g_poseMutex);
        if (!g_published.valid || ::GetTickCount64() - g_published.tick > kFreshMs) {
            return false;
        }
        settings.seatX.store(settings.seatX.load() + g_headRecentred.x);
        settings.seatY.store(settings.seatY.load() + g_headRecentred.y);
        settings.seatZ.store(settings.seatZ.load() + g_headRecentred.z);
        ++g_geometryGeneration;
    }
    GVR_INFO("head tracker: seat offset now (%.3f, %.3f, %.3f) m", settings.seatX.load(),
             settings.seatY.load(), settings.seatZ.load());
    // Position only: which way is "forward" stays as the last recentre left it.
    g_recenterPositionRequested.store(true);
    return true;
}

void RequestMark() {
    g_markRequested.store(true);
}

bool WantHudSplit() {
    // Unlocked reads of two flags: a frame of disagreement is harmless.
    return g_immersive.load() && g_tracker.running && g_headsetActive.load() &&
           vr12::GetSettings().hudMode.load() != 0;
}

bool WantUiWatch() {
    return g_tracker.running && g_headsetActive.load();
}

void SetImmersive(bool immersive) {
    g_immersive.store(immersive);
}

bool AcquireRenderEye(RenderEye* eye) {
    std::lock_guard<std::mutex> lock(g_poseMutex);
    if (!g_published.valid || ::GetTickCount64() - g_published.tick > kFreshMs) {
        return false;
    }
    eye->eye = g_published.eye;
    eye->pose = g_published.recentred;
    eye->tanHalfHorizontal = g_published.tanHalfHorizontal;
    eye->tanHalfVertical = g_published.tanHalfVertical;
    g_applied = g_published;
    const auto& settings = vr12::GetSettings();
    g_applied.geometry.worldScale = settings.unitsPerMetre.load();
    g_applied.geometry.seat = {settings.seatX.load(), settings.seatY.load(), settings.seatZ.load()};
    g_appliedPending = true;
    return true;
}

namespace {
XrFovf ClipFov(XrFovf fov, float tanH, float tanV) {
    const float h = std::atan(tanH);
    const float v = std::atan(tanV);
    fov.angleLeft = (std::max)(fov.angleLeft, -h);
    fov.angleRight = (std::min)(fov.angleRight, h);
    fov.angleUp = (std::min)(fov.angleUp, v);
    fov.angleDown = (std::max)(fov.angleDown, -v);
    return fov;
}
}  // namespace

void SetRenderedTangents(float tanH, float tanV) {
    if (!(tanH > 0.05f && tanH < 20.0f && tanV > 0.05f && tanV < 20.0f)) return;
    std::lock_guard<std::mutex> lock(g_poseMutex);
    if (!g_appliedPending) return;
    g_applied.tanHalfHorizontal = tanH;
    g_applied.tanHalfVertical = tanV;
    g_applied.fov = ClipFov(g_applied.fov, tanH, tanV);
    g_applied.otherFov = ClipFov(g_applied.otherFov, tanH, tanV);
    static float loggedH = 0.0f;
    static float loggedV = 0.0f;
    if (std::fabs(loggedH - tanH) > 1e-3f || std::fabs(loggedV - tanV) > 1e-3f) {
        loggedH = tanH;
        loggedV = tanV;
        GVR_INFO("head tracker: game renders %.1f x %.1f degrees (eye asks %.1f x %.1f); "
                 "eye view clipped to it",
                 2.0f * std::atan(tanH) * 57.29578f, 2.0f * std::atan(tanV) * 57.29578f,
                 2.0f * std::atan(g_published.tanHalfHorizontal) * 57.29578f,
                 2.0f * std::atan(g_published.tanHalfVertical) * 57.29578f);
    }
}

void SetRenderCameraBase(const float* matrix) {
    if (!afw::SupportedGame(vr12::CurrentGame().steamAppId) ||
        !vr12::GetSettings().afwEnabled.load()) return;
    std::lock_guard lock(g_poseMutex);
    if (!g_appliedPending) return;
    for (int i = 0; i < 16; ++i)
        if (!std::isfinite(matrix[i])) return;
    std::memcpy(g_applied.base, matrix, sizeof(g_applied.base));
    const auto& settings = vr12::GetSettings();
    g_applied.unitsPerMetre = settings.unitsPerMetre.load();
    g_applied.seat = {settings.seatX.load(), settings.seatY.load(), settings.seatZ.load()};
    g_applied.baseValid = true;
}

void SetRenderClipPlanes(float nearPlane, float farPlane) {
    if (!afw::SupportedGame(vr12::CurrentGame().steamAppId) ||
        !vr12::GetSettings().afwEnabled.load()) return;
    std::lock_guard lock(g_poseMutex);
    if (!g_appliedPending) return;
    const float nearOverride = vr12::GetSettings().afwNear.load();
    if (nearOverride > 0.0f) nearPlane = nearOverride;
    g_applied.nearPlane = nearPlane;
    g_applied.farPlane = farPlane;
}

void AfwCommandListsSubmitted(ID3D12CommandQueue* queue, unsigned count,
                              ID3D12CommandList* const* lists) {
    g_afwInputs.Submitted(queue, count, lists);
}

void SealAfwFrame() {
    if (g_afwFatal.load()) vr12::GetSettings().afwEnabled.store(false);
    if (!g_afwInputs.Seal()) {
        vr12::GetSettings().afwEnabled.store(false);
        if (!g_afwFatal.exchange(true))
            SetAfwStatus("capture retirement failed; restart required");
    }
}

const char* AfwStatus() { return g_afwStatus.load(); }

void RecenterHead() {
    ++g_geometryGeneration;
    g_recenterRequested.store(true);
}

}  // namespace fmvr::xr12
