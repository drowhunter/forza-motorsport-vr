#pragma once

#include <d3d12.h>
#include <cstdint>

// The game's temporal-upscaler inputs (depth, motion vectors, colour) at the
// moment it asks the upscaler to run: what PureDark's AFW plugin needs to
// synthesise the eye the game did not render. GridLegendsVR took these from
// XeSS (directly or through OptiScaler); Forza Motorsport ships DLSS through
// NVIDIA Streamline, so here they come from integrations/streamline_guides.cpp.
// The struct keeps GridLegendsVR's layout and XeSS-style flag meanings so
// integrations/afw_inputs.cpp is unchanged apart from the resource states.
namespace fmvr::guides {

// initFlags bits (XeSS init-flag values, kept for afw_inputs.cpp).
constexpr uint32_t kHighResolutionMotion = 1;
constexpr uint32_t kInvertedDepth = 2;
constexpr uint32_t kNdcMotion = 0x10;
constexpr uint32_t kJitteredMotion = 0x80;

struct Guides {
    uint32_t size = sizeof(Guides);
    uint32_t initFlags = 0;
    uint64_t context = 0;  // identity only (the Streamline viewport); never dereferenced
    ID3D12GraphicsCommandList* commandList = nullptr;
    ID3D12Resource* color = nullptr;
    ID3D12Resource* depth = nullptr;
    ID3D12Resource* motion = nullptr;
    uint32_t renderWidth = 0;
    uint32_t renderHeight = 0;
    uint32_t outputWidth = 0;
    uint32_t outputHeight = 0;
    uint32_t colorX = 0;
    uint32_t colorY = 0;
    uint32_t depthX = 0;
    uint32_t depthY = 0;
    uint32_t motionX = 0;
    uint32_t motionY = 0;
    uint32_t outputX = 0;
    uint32_t outputY = 0;
    // Multiplies a raw motion vector into pixels of the motion texture.
    float motionScaleX = 0;
    float motionScaleY = 0;
    float jitterX = 0;
    float jitterY = 0;
    uint32_t reset = 0;
    // D3D12_RESOURCE_STATES the depth / motion textures are in when the
    // guides are handed over; the consumer must leave them in that state.
    uint32_t depthState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    uint32_t motionState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    uint32_t pad = 0;
};

// Resources are borrowed for this call only, before upscaler evaluation.
// The consumer must preserve resource states and record work on commandList.
using GuideCallback = void(__cdecl*)(const Guides*, void*);

void SetGuideConsumer(GuideCallback callback, void* context = nullptr);

// Called from DllMain: installs the GetProcAddress interception that wraps
// Streamline's slSetTag / slSetConstants / slEvaluateFeature when the game
// looks them up. Memory writes only; safe under the loader lock.
void InstallEarly();

// Present cadence: falls back to wrapping an already-loaded sl.interposer.dll
// export table, and logs what was seen. Cheap after the first second.
void Poll();

// Logs the time the game spent in slReflexSleep since the last call.
void LogReflexTiming(unsigned frames);
// The game thread that calls slReflexSleep (once per frame), or 0.
unsigned long ReflexThread();

// True once slEvaluateFeature is wrapped.
bool Hooked();
// DLSS evaluations seen by the hook.
unsigned long long EvaluateCalls();
// Short line for the overlay: which source the guides come from, or why none.
const char* SourceText();

struct Resolution {
    unsigned inputWidth = 0;   // what the game renders before upscaling
    unsigned inputHeight = 0;
    unsigned outputWidth = 0;  // what DLSS upscales to
    unsigned outputHeight = 0;
};
// The latest upscale, if DLSS ran in the last second. Any thread.
bool CurrentResolution(Resolution* resolution);
void NoteResolution(unsigned inputWidth, unsigned inputHeight, unsigned outputWidth,
                    unsigned outputHeight);

// The camera the game last handed to DLSS (sl::Constants), in the game's
// world. Diagnostic for the camera hunt (docs/ENGINE-NOTES.md): it is the
// renderer's own view of the camera. False if none in the last second.
struct DlssCamera {
    float position[3];
    float up[3];
    float right[3];
    float forward[3];
    float nearPlane;
    float farPlane;
    float fov;  // radians, vertical as passed by the game (Streamline: "cameraFOV")
    float aspect;
    float viewToClip[16];
};
bool LastDlssCamera(DlssCamera* camera);

}  // namespace fmvr::guides
