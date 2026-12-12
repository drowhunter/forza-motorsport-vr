// In windowed mode Forza Motorsport sizes its window to the monitor
// ("Native window resolution") on its own schedule, and takes the aspect of
// its 3D view from that size, whatever size the window and swapchain end up.
// So the monitor the game measures is reported as the render size the
// headset needs: the game then picks that size itself and everything
// (window, swapchain, view aspect) agrees. Import-table redirects in the
// executable only (no code is modified). docs/DECISIONS.md 17.

#include "hooks/monitor_spoof.h"

#include <windows.h>

#include <atomic>

#include "common/import_hook.h"
#include "common/util/log.h"
#include "ui/overlay12.h"
#include "vr12_settings.h"

namespace fmvr::hooks12 {
namespace {

using PFN_GetMonitorInfoW = BOOL(WINAPI*)(HMONITOR, LPMONITORINFO);
using PFN_EnumDisplaySettingsW = BOOL(WINAPI*)(LPCWSTR, DWORD, DEVMODEW*);
using PFN_GetSystemMetrics = int(WINAPI*)(int);

PFN_GetMonitorInfoW g_getMonitorInfo = nullptr;
PFN_EnumDisplaySettingsW g_enumDisplaySettings = nullptr;
PFN_GetSystemMetrics g_getSystemMetrics = nullptr;
std::atomic<int> g_logged{0};

bool Wanted(unsigned* width, unsigned* height) {
    return vr12::GetSettings().monitorSpoof.load() && ui12::WantedRenderSize(width, height);
}

bool LogThis() {
    return g_logged.fetch_add(1, std::memory_order_relaxed) < 40;
}

BOOL WINAPI GetMonitorInfoDetour(HMONITOR monitor, LPMONITORINFO info) {
    const BOOL result = g_getMonitorInfo(monitor, info);
    unsigned width = 0;
    unsigned height = 0;
    if (!result || info == nullptr || !Wanted(&width, &height)) return result;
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
    const BOOL result = g_enumDisplaySettings(device, mode, devMode);
    unsigned width = 0;
    unsigned height = 0;
    // Only the current mode: the list of modes stays real for full screen.
    if (!result || devMode == nullptr || mode != ENUM_CURRENT_SETTINGS ||
        !Wanted(&width, &height)) {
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
    if ((index != SM_CXSCREEN && index != SM_CYSCREEN) || !Wanted(&width, &height)) return real;
    const int spoofed = static_cast<int>(index == SM_CXSCREEN ? width : height);
    if (LogThis()) {
        GVR_INFO("monitor spoof: GetSystemMetrics(%s) %d -> %d",
                 index == SM_CXSCREEN ? "SM_CXSCREEN" : "SM_CYSCREEN", real, spoofed);
    }
    return spoofed;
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
}

}  // namespace fmvr::hooks12
