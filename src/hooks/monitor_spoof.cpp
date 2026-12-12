// In windowed mode Forza Motorsport sizes its window to the monitor
// ("Native window resolution") on its own schedule, and takes the aspect of
// its 3D view from that size, whatever size the window and swapchain end up.
// So the monitor the game measures is reported as the render size the
// headset needs: the game then picks that size itself and everything
// (window, swapchain, view aspect) agrees. Import-table redirects in the
// executable only (no code is modified). docs/DECISIONS.md 17.

#include "hooks/monitor_spoof.h"
#include "hooks/window_spoof.h"

#include <windows.h>

#include <dxgi1_6.h>

#include <atomic>
#include <cstring>

#include "common/import_hook.h"
#include "common/vtable_hook.h"
#include "common/util/log.h"
#include "ui/overlay12.h"
#include "vr12_settings.h"

namespace fmvr::hooks12 {
namespace {

using PFN_GetMonitorInfoW = BOOL(WINAPI*)(HMONITOR, LPMONITORINFO);
using PFN_EnumDisplaySettingsW = BOOL(WINAPI*)(LPCWSTR, DWORD, DEVMODEW*);
using PFN_GetSystemMetrics = int(WINAPI*)(int);
using PFN_EnumDisplayMonitors = BOOL(WINAPI*)(HDC, LPCRECT, MONITORENUMPROC, LPARAM);

PFN_GetMonitorInfoW g_getMonitorInfo = nullptr;
PFN_EnumDisplaySettingsW g_enumDisplaySettings = nullptr;
PFN_GetSystemMetrics g_getSystemMetrics = nullptr;
PFN_EnumDisplayMonitors g_enumDisplayMonitors = nullptr;
std::atomic<int> g_logged{0};

bool Wanted(unsigned* width, unsigned* height, int bit) {
    const vr12::Settings& settings = vr12::GetSettings();
    if (!settings.monitorSpoof.load() || (settings.monitorSpoofMask.load() & bit) == 0) {
        return false;
    }
    int w = 0;
    int h = 0;
    if (WindowSpoofActive()) {
        if (!VirtualClientSize(&w, &h)) return false;
        *width = static_cast<unsigned>(w);
        *height = static_cast<unsigned>(h);
        return true;
    }
    return ui12::WantedRenderSize(width, height);
}

bool LogThis() {
    return g_logged.fetch_add(1, std::memory_order_relaxed) < 40;
}

BOOL WINAPI GetMonitorInfoDetour(HMONITOR monitor, LPMONITORINFO info) {
    const BOOL result = g_getMonitorInfo(monitor, info);
    unsigned width = 0;
    unsigned height = 0;
    if (!result || info == nullptr || !Wanted(&width, &height, 2)) return result;
    const RECT real = info->rcMonitor;
    info->rcMonitor.right = info->rcMonitor.left + static_cast<LONG>(width);
    info->rcMonitor.bottom = info->rcMonitor.top + static_cast<LONG>(height);
    info->rcWork = info->rcMonitor;
    if (LogThis()) {
        GVR_INFO("monitor spoof: GetMonitorInfo %ldx%ld -> %ux%u", real.right - real.left,
                 real.bottom - real.top, width, height);
    }
    return result;
}

BOOL WINAPI EnumDisplaySettingsDetour(LPCWSTR device, DWORD mode, DEVMODEW* devMode) {
    static std::atomic<unsigned> listed{0};
    BOOL result = g_enumDisplaySettings(device, mode, devMode);
    unsigned width = 0;
    unsigned height = 0;
    // The mode list (bit 64): one mode at the render size after the real ones.
    if (!result && devMode != nullptr && mode != ENUM_CURRENT_SETTINGS &&
        mode != ENUM_REGISTRY_SETTINGS && mode > 0 && Wanted(&width, &height, 64)) {
        DEVMODEW previous{};
        previous.dmSize = sizeof(previous);
        DEVMODEW current{};
        current.dmSize = sizeof(current);
        if (g_enumDisplaySettings(device, mode - 1, &previous) &&
            g_enumDisplaySettings(device, ENUM_CURRENT_SETTINGS, &current)) {
            const WORD extra = devMode->dmDriverExtra;
            current.dmDriverExtra = 0;
            std::memcpy(devMode, &current, sizeof(DEVMODEW));
            devMode->dmDriverExtra = extra;
            devMode->dmPelsWidth = width;
            devMode->dmPelsHeight = height;
            if (LogThis()) {
                GVR_INFO("monitor spoof: EnumDisplaySettings mode %lu added: %ux%u", mode, width,
                         height);
            }
            return TRUE;
        }
    }
    if (result && devMode != nullptr && mode != ENUM_CURRENT_SETTINGS &&
        mode != ENUM_REGISTRY_SETTINGS && listed.fetch_add(1) < 3 && LogThis()) {
        GVR_INFO("monitor spoof: the game lists display modes (mode %lu: %lux%lu)", mode,
                 devMode->dmPelsWidth, devMode->dmPelsHeight);
    }
    // Only the current mode: the list of modes stays real for full screen.
    if (!result || devMode == nullptr || mode != ENUM_CURRENT_SETTINGS ||
        !Wanted(&width, &height, 4)) {
        return result;
    }
    if (LogThis()) {
        GVR_INFO("monitor spoof: EnumDisplaySettings current %lux%lu -> %ux%u",
                 devMode->dmPelsWidth, devMode->dmPelsHeight, width, height);
    }
    devMode->dmPelsWidth = width;
    devMode->dmPelsHeight = height;
    return result;
}

int WINAPI GetSystemMetricsDetour(int index) {
    const int real = g_getSystemMetrics(index);
    unsigned width = 0;
    unsigned height = 0;
    if ((index != SM_CXSCREEN && index != SM_CYSCREEN) || !Wanted(&width, &height, 1)) return real;
    const int spoofed = static_cast<int>(index == SM_CXSCREEN ? width : height);
    if (LogThis()) {
        GVR_INFO("monitor spoof: GetSystemMetrics(%s) %d -> %d",
                 index == SM_CXSCREEN ? "SM_CXSCREEN" : "SM_CYSCREEN", real, spoofed);
    }
    return spoofed;
}


// EnumDisplayMonitors hands each monitor's rectangle to the game's callback.
struct EnumContext {
    MONITORENUMPROC callback;
    LPARAM data;
};

BOOL CALLBACK EnumMonitorRelay(HMONITOR monitor, HDC dc, LPRECT rect, LPARAM data) {
    const auto* context = reinterpret_cast<const EnumContext*>(data);
    unsigned width = 0;
    unsigned height = 0;
    RECT copy{};
    if (rect != nullptr) copy = *rect;
    MONITORINFO info{sizeof(info)};
    // Only the primary monitor is reported at the render size.
    if (rect != nullptr && Wanted(&width, &height, 32) && g_getMonitorInfo != nullptr &&
        g_getMonitorInfo(monitor, &info) && (info.dwFlags & MONITORINFOF_PRIMARY)) {
        if (LogThis()) {
            GVR_INFO("monitor spoof: EnumDisplayMonitors %ldx%ld -> %ux%u", copy.right - copy.left,
                     copy.bottom - copy.top, width, height);
        }
        copy.right = copy.left + static_cast<LONG>(width);
        copy.bottom = copy.top + static_cast<LONG>(height);
    }
    return context->callback(monitor, dc, rect != nullptr ? &copy : nullptr, context->data);
}

BOOL WINAPI EnumDisplayMonitorsDetour(HDC dc, LPCRECT clip, MONITORENUMPROC callback,
                                      LPARAM data) {
    if (callback == nullptr) return g_enumDisplayMonitors(dc, clip, callback, data);
    EnumContext context{callback, data};
    return g_enumDisplayMonitors(dc, clip, &EnumMonitorRelay,
                                 reinterpret_cast<LPARAM>(&context));
}

// --- DXGI outputs ------------------------------------------------------------
// IDXGIOutput: IDXGIObject (7), GetDesc (7), GetDisplayModeList (8);
// IDXGIOutput1::GetDisplayModeList1 (19); IDXGIOutput6::GetDesc1 (27).
constexpr size_t kOutputGetDesc = 7;
constexpr size_t kOutputModeList = 8;
constexpr size_t kOutputModeList1 = 19;
constexpr size_t kOutputGetDesc1 = 27;
VTableHook g_outputGetDesc;
VTableHook g_outputModeList;
VTableHook g_outputModeList1;
VTableHook g_outputGetDesc1;
std::atomic<int> g_outputLogged{0};

bool LogOutput() {
    return g_outputLogged.fetch_add(1, std::memory_order_relaxed) < 40;
}

void SpoofRect(RECT* rect, const char* via) {
    unsigned width = 0;
    unsigned height = 0;
    const RECT real = *rect;
    const bool spoof = Wanted(&width, &height, 8);
    if (spoof) {
        rect->right = rect->left + static_cast<LONG>(width);
        rect->bottom = rect->top + static_cast<LONG>(height);
    }
    if (LogOutput()) {
        GVR_INFO("monitor spoof: %s desktop %ldx%ld%s", via, real.right - real.left,
                 real.bottom - real.top, spoof ? " -> render size" : "");
    }
}

HRESULT STDMETHODCALLTYPE OutputGetDescDetour(IDXGIOutput* self, DXGI_OUTPUT_DESC* desc) {
    using Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGIOutput*, DXGI_OUTPUT_DESC*);
    const HRESULT result = g_outputGetDesc.Original<Fn>()(self, desc);
    if (SUCCEEDED(result) && desc != nullptr) SpoofRect(&desc->DesktopCoordinates, "IDXGIOutput::GetDesc");
    return result;
}

HRESULT STDMETHODCALLTYPE OutputGetDesc1Detour(IDXGIOutput6* self, DXGI_OUTPUT_DESC1* desc) {
    using Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGIOutput6*, DXGI_OUTPUT_DESC1*);
    const HRESULT result = g_outputGetDesc1.Original<Fn>()(self, desc);
    if (SUCCEEDED(result) && desc != nullptr) SpoofRect(&desc->DesktopCoordinates, "IDXGIOutput6::GetDesc1");
    return result;
}

// The mode list: every mode at the real desktop size is reported at the
// render size instead (bit 16); otherwise only logged.
template <typename Mode>
void SpoofModes(const char* via, DXGI_FORMAT format, UINT* count, Mode* modes) {
    if (count == nullptr) return;
    if (modes == nullptr) {
        if (LogOutput()) GVR_INFO("monitor spoof: %s(format %d) count %u", via, format, *count);
        return;
    }
    UINT maxWidth = 0;
    UINT maxHeight = 0;
    for (UINT i = 0; i < *count; ++i) {
        if (modes[i].Width * modes[i].Height > maxWidth * maxHeight) {
            maxWidth = modes[i].Width;
            maxHeight = modes[i].Height;
        }
    }
    unsigned width = 0;
    unsigned height = 0;
    const bool spoof = Wanted(&width, &height, 16);
    unsigned replaced = 0;
    if (spoof) {
        for (UINT i = 0; i < *count; ++i) {
            if (modes[i].Width == maxWidth && modes[i].Height == maxHeight) {
                modes[i].Width = width;
                modes[i].Height = height;
                ++replaced;
            }
        }
    }
    if (LogOutput()) {
        GVR_INFO("monitor spoof: %s(format %d) %u modes, largest %ux%u%s", via, format, *count,
                 maxWidth, maxHeight, replaced ? " -> render size" : "");
    }
}

HRESULT STDMETHODCALLTYPE OutputModeListDetour(IDXGIOutput* self, DXGI_FORMAT format, UINT flags,
                                               UINT* count, DXGI_MODE_DESC* modes) {
    using Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGIOutput*, DXGI_FORMAT, UINT, UINT*, DXGI_MODE_DESC*);
    const HRESULT result = g_outputModeList.Original<Fn>()(self, format, flags, count, modes);
    if (SUCCEEDED(result)) SpoofModes("IDXGIOutput::GetDisplayModeList", format, count, modes);
    return result;
}

HRESULT STDMETHODCALLTYPE OutputModeList1Detour(IDXGIOutput1* self, DXGI_FORMAT format,
                                                UINT flags, UINT* count, DXGI_MODE_DESC1* modes) {
    using Fn =
        HRESULT(STDMETHODCALLTYPE*)(IDXGIOutput1*, DXGI_FORMAT, UINT, UINT*, DXGI_MODE_DESC1*);
    const HRESULT result = g_outputModeList1.Original<Fn>()(self, format, flags, count, modes);
    if (SUCCEEDED(result)) SpoofModes("IDXGIOutput1::GetDisplayModeList1", format, count, modes);
    return result;
}

template <typename Fn>
void Redirect(const char* name, Fn* original, Fn detour) {
    void** slot = FindImportSlot(::GetModuleHandleW(nullptr), "USER32.dll", name);
    if (slot == nullptr) {
        GVR_WARN("monitor spoof: the game does not import %s", name);
        return;
    }
    *original = reinterpret_cast<Fn>(*slot);
    if (!WriteImport(slot, reinterpret_cast<void*>(detour))) {
        GVR_WARN("monitor spoof: could not redirect %s", name);
        *original = nullptr;
    }
}

}  // namespace

void InstallMonitorSpoof() {
    if (!vr12::GetSettings().monitorSpoof.load()) {
        GVR_WARN("monitor_spoof = 0: the game sizes its window to the real monitor");
        return;
    }
    Redirect("GetMonitorInfoW", &g_getMonitorInfo, &GetMonitorInfoDetour);
    Redirect("EnumDisplaySettingsW", &g_enumDisplaySettings, &EnumDisplaySettingsDetour);
    Redirect("GetSystemMetrics", &g_getSystemMetrics, &GetSystemMetricsDetour);
    Redirect("EnumDisplayMonitors", &g_enumDisplayMonitors, &EnumDisplayMonitorsDetour);
}

void HookDxgiOutputs(IDXGIFactory1* factory) {
    if (!vr12::GetSettings().monitorSpoof.load() || factory == nullptr) return;
    IDXGIAdapter1* adapter = nullptr;
    for (UINT a = 0; factory->EnumAdapters1(a, &adapter) != DXGI_ERROR_NOT_FOUND; ++a) {
        IDXGIOutput* output = nullptr;
        const bool found = SUCCEEDED(adapter->EnumOutputs(0, &output)) && output != nullptr;
        adapter->Release();
        if (!found) continue;
        g_outputGetDesc.Install(output, kOutputGetDesc, reinterpret_cast<void*>(&OutputGetDescDetour));
        g_outputModeList.Install(output, kOutputModeList,
                                 reinterpret_cast<void*>(&OutputModeListDetour));
        IDXGIOutput1* output1 = nullptr;
        if (SUCCEEDED(output->QueryInterface(IID_PPV_ARGS(&output1)))) {
            g_outputModeList1.Install(output1, kOutputModeList1,
                                      reinterpret_cast<void*>(&OutputModeList1Detour));
            output1->Release();
        }
        IDXGIOutput6* output6 = nullptr;
        if (SUCCEEDED(output->QueryInterface(IID_PPV_ARGS(&output6)))) {
            g_outputGetDesc1.Install(output6, kOutputGetDesc1,
                                     reinterpret_cast<void*>(&OutputGetDesc1Detour));
            output6->Release();
        }
        output->Release();
        GVR_INFO("monitor spoof: DXGI output queries watched (adapter %u)", a);
        return;
    }
    GVR_WARN("monitor spoof: no DXGI output found to watch");
}

}  // namespace fmvr::hooks12
