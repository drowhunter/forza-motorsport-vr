// Entry point of ForzaMotorsportVR, built as dxgi.dll and placed beside
// forza_steamworks_release_final.exe.
//
// In any other process that loads it from the game folder (crash reporter,
// helper tools) it is a plain forwarding proxy: no log, no hooks.

#include <windows.h>

#include <cstdio>
#include <string>

#include "hooks/dx12_hooks.h"
#include "hooks/monitor_spoof.h"
#include "hooks/window_spoof.h"
#include "hooks/frame_probe.h"
#include "hooks/debug_output_mute.h"
#include "common/crash_log.h"
#include "common/util/log.h"
#include "common/util/paths.h"
#include "vr12_game.h"
#include "vr12_settings.h"
#include "vr12_game_config.h"
#include "integrations/upscaler_guides.h"

namespace {

// Hook installation creates D3D objects, which loads graphics drivers, which
// is not legal under the loader lock. Do it from a thread, not DllMain.
DWORD WINAPI InitThread(LPVOID) {
    using namespace fmvr;

    // No log unless the ini asks for one (`log = 1`; on by default only in
    // debug builds). Settings were loaded in DllMain.
    if (vr12::GetSettings().logEnabled.load()) {
        log::Init(false);
        log::SetMinLevel(log::Level::Trace);
    } else {
        log::SetMinLevel(log::Level::Off);
    }
    crashlog::Install();

    GVR_INFO("ForzaMotorsportVR %s starting in %ls", FMVR_VERSION, ProcessName().c_str());
    GVR_INFO("game directory: %ls", ModuleDirectory().c_str());

    vr12::LogStartupConfig();

    if (!hooks12::InstallDx12Hooks()) {
        GVR_ERROR("dx12 hook installation failed; running as a plain forwarding proxy");
        return 1;
    }
    GVR_INFO("waiting for the game's swapchain");
    return 0;
}

bool g_active = false;

// Tests: forzavr_xr_runtime.txt next to the DLL names an OpenXR runtime
// manifest for this process only (the Game Pass copy restarts itself through
// its package, which drops an XR_RUNTIME_JSON set by the launcher).
void UseTestRuntime() {
    const std::wstring path = fmvr::ModuleFile(L"forzavr_xr_runtime.txt");
    FILE* file = nullptr;
    if (_wfopen_s(&file, path.c_str(), L"rb") != 0 || file == nullptr) return;
    char text[MAX_PATH] = {};
    const size_t read = std::fread(text, 1, sizeof(text) - 1, file);
    std::fclose(file);
    std::string manifest(text, read);
    while (!manifest.empty() && (manifest.back() == '\r' || manifest.back() == '\n' ||
                                 manifest.back() == ' ')) {
        manifest.pop_back();
    }
    if (!manifest.empty()) ::SetEnvironmentVariableA("XR_RUNTIME_JSON", manifest.c_str());
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
    switch (reason) {
        case DLL_PROCESS_ATTACH: {
            fmvr::SetSelfModule(module);
            ::DisableThreadLibraryCalls(module);
            g_active = fmvr::vr12::IsGameProcess();
            if (!g_active) {
                break;
            }
            UseTestRuntime();
            fmvr::vr12::ApplyGameConfigAtStartup();
            // Before the game's code runs and looks Streamline up.
            if (fmvr::vr12::GetSettings().dlssGuides.load()) {
                fmvr::guides::InstallEarly();
            }
            fmvr::frameprobe::Install();
            fmvr::hooks12::InstallMonitorSpoof();
            fmvr::hooks12::InstallWindowSpoof();
            if (fmvr::vr12::GetSettings().muteDebugOutput.load()) {
                fmvr::hooks12::MuteGameDebugOutput();
            }
            HANDLE thread = ::CreateThread(nullptr, 0, &InitThread, nullptr, 0, nullptr);
            if (thread != nullptr) {
                ::CloseHandle(thread);
            }
            break;
        }

        case DLL_PROCESS_DETACH:
            if (!g_active) {
                break;
            }
            fmvr::crashlog::NoteProcessDetach(reserved != nullptr);
            if (reserved == nullptr) {
                fmvr::hooks12::RemoveDx12Hooks();
            }
            fmvr::log::Shutdown();
            break;

        default:
            break;
    }
    return TRUE;
}
