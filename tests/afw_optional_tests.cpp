#include <windows.h>
#include <cstdio>
#include <filesystem>
#include <stdexcept>
#include "openxr/afw_plugin.h"
#include "common/util/paths.h"

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
int main() {
    namespace fs = std::filesystem;
    const fs::path root = fmvr::ModuleDirectory();
    const auto nested = root / L"THIRD_PARTY" / L"PureDarkAFW";
    const auto rootDll = root / L"PDAFWPlugin.dll";
    const auto nestedDll = nested / L"PDAFWPlugin.dll";
    try {
        Require(!fs::exists(rootDll) && !fs::exists(nestedDll),
                "isolated test folder contains a plugin; refusing to overwrite it");
        Require(!fmvr::xr12::AfwPlugin::Available(), "absent AFW reported available");
        fmvr::xr12::AfwPlugin plugin;
        Require(!plugin.EnsureLoaded(nullptr, nullptr) &&
                plugin.state() == fmvr::xr12::AfwPlugin::State::kMissing,
                "absent AFW did not disable itself");
        const auto makeMarker = [](const fs::path& path) {
            FILE* file = nullptr;
            Require(_wfopen_s(&file, path.c_str(), L"wb") == 0 && file,
                    "cannot create optional-file test marker");
            std::fputs("not an executable; availability check only", file);
            std::fclose(file);
        };
        makeMarker(rootDll);
        Require(fmvr::xr12::AfwPlugin::Available(), "legacy root plugin not detected");
        fs::remove(rootDll);
        fs::create_directories(nested);
        makeMarker(nestedDll);
        Require(fmvr::xr12::AfwPlugin::Available(), "THIRD_PARTY plugin not detected");
        fs::remove(nestedDll);
        Require(!fmvr::xr12::AfwPlugin::Available(), "removed plugin still available");
        std::puts("Optional AFW absence, legacy root and THIRD_PARTY detection passed");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "AFW optional tests: %s\n", error.what());
        return 1;
    }
}
