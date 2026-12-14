#include "openxr/ofxr_layer.h"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

#include "common/util/log.h"
#include "common/util/paths.h"
#include "vr12_settings.h"

namespace fmvr::xr12 {
namespace {

constexpr wchar_t kDll[] = L"XR_APILAYER_XRFrameBridge_diagnostic.dll";

bool FileExists(const std::wstring& path) {
    const DWORD attributes = ::GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

bool ReadEnvironment(const wchar_t* name, std::wstring* previous, bool* existed) {
    ::SetLastError(ERROR_SUCCESS);
    const DWORD size = ::GetEnvironmentVariableW(name, nullptr, 0);
    *existed = ::GetLastError() != ERROR_ENVVAR_NOT_FOUND;
    if (size == 0) {
        return !*existed || ::GetLastError() == ERROR_SUCCESS;
    }
    previous->resize(size);
    const DWORD read = ::GetEnvironmentVariableW(name, previous->data(), size);
    if (read == 0 || read >= size) {
        return false;
    }
    previous->resize(read);
    return true;
}

bool RestoreEnvironment(const wchar_t* name, const std::wstring& previous, bool existed) {
    if (!::SetEnvironmentVariableW(name, existed ? previous.c_str() : nullptr)) {
        GVR_ERROR("OFXR: could not restore %ls (%lu)", name, ::GetLastError());
        return false;
    }
    return true;
}

struct LayerPath {
    const wchar_t* name = L"XR_API_LAYER_PATH";
    std::wstring previous;
    bool existed = false;
    bool changed = false;

    ~LayerPath() {
        if (changed) RestoreEnvironment(name, previous, existed);
    }
    bool Set(const std::wstring& folder) {
        if (!ReadEnvironment(name, &previous, &existed)) return false;
        std::wstring path = folder;
        if (!previous.empty()) path += L";" + previous;
        changed = ::SetEnvironmentVariableW(name, path.c_str()) != FALSE;
        return changed;
    }
    bool SetValue(const wchar_t* variable, const wchar_t* value) {
        name = variable;
        if (!ReadEnvironment(name, &previous, &existed)) return false;
        changed = ::SetEnvironmentVariableW(name, value) != FALSE;
        return changed;
    }
    bool Restore() {
        if (!changed) return true;
        if (!RestoreEnvironment(name, previous, existed)) return false;
        changed = false;
        return true;
    }
};

bool WriteIni(const std::wstring& ini, const wchar_t* section, const wchar_t* key,
              const wchar_t* value) {
    if (::WritePrivateProfileStringW(section, key, value, ini.c_str())) return true;
    GVR_ERROR("OFXR: could not write [%ls] %ls in %ls (%lu)", section, key, ini.c_str(),
              ::GetLastError());
    return false;
}

struct IniKey {
    const wchar_t* section;
    const wchar_t* key;
    std::wstring value;
};

bool WriteKeys(const std::wstring& ini, const std::vector<IniKey>& keys) {
    bool ok = true;
    for (const auto& entry : keys) ok = WriteIni(ini, entry.section, entry.key, entry.value.c_str()) && ok;
    // Flush the profile cache so the layer reads what was just written.
    ::WritePrivateProfileStringW(nullptr, nullptr, nullptr, ini.c_str());
    return ok;
}

std::wstring ExecutableName() {
    wchar_t path[32768]{};
    const DWORD length = ::GetModuleFileNameW(nullptr, path, 32768);
    if (length == 0 || length >= 32768) return L"";
    const wchar_t* slash = std::wcsrchr(path, L'\\');
    return slash ? slash + 1 : path;
}

}  // namespace

bool OfxrLayer::Fail(const char* operation) {
    GVR_ERROR("OFXR: %s; generation unavailable, restart with frame_generation = off", operation);
    status_ = Status::Failed;
    return false;
}

// OFXR-Bridge 0.4.x has two configuration files. ofxr_bridge.ini beside the
// layer DLL holds the layer's own switches; the per-game profile
// (<profile dir>\Profiles\<game exe>.ini, seeded from <profile dir>\ofxr-bridge.ini)
// is what its runtime applies, and that directory defaults to the user's
// %LOCALAPPDATA%\ofxr-bridge. OFXR_BRIDGE_PROFILE_DIR points it at our private
// folder instead, so a tray install's own settings are never read or written.
// Every start rewrites the keys below: AER framegen at 2X on the OFXR optical
// flow route, colour only (no motion vectors, no Hybrid/DLSS-G, no 4X stage).
// Key names are from OFXR-Bridge v0.4.0 src/common/embedded_control.cpp and
// src/common/autonomous_control.cpp.
bool OfxrLayer::Prepare(const std::wstring& folder) {
    if (!FileExists(folder + L"\\ofxr_explicit.json") ||
        !FileExists(folder + L"\\" + kDll)) {
        GVR_WARN("OFXR: payload missing in %ls (need the OFXR-Bridge 0.4.x layer DLL and "
                 "ofxr_explicit.json); using ordinary rendering", Folder);
        status_ = Status::Unavailable;
        return false;
    }
    const auto& settings = vr12::GetSettings();
    const std::wstring backend = std::to_wstring(settings.ofxrBackend.load());
    const std::wstring scale = std::to_wstring(settings.ofxrScale.load());

    // Generation stays off until the first fresh pair (Enable), whatever a
    // previous run or the F10 menu left behind.
    const std::vector<IniKey> layerKeys = {
        {L"ofxr", L"enabled", L"0"},
        {L"ofxr", L"AdvancedMode", L"0"},
        {L"ofxr", L"frame_generation", L"ofxr"},
        {L"ofxr", L"backend", L"fidelityfx"},
        {L"ofxr", L"motion_vectors", L"off"},
        {L"ofxr", L"dlss_flow_hybrid", L"0"},
        {L"ofxr", L"independent_aer_double", L"0"},
        {L"experimental", L"ofr_enabled", L"1"},
        {L"experimental", L"ofr_backend", backend},
        {L"experimental", L"ofr_scale", scale},
        {L"experimental", L"ofr_swap", L"0"},
        {L"overlay", L"position", L"off"},
    };
    if (!WriteKeys(folder + L"\\ofxr_bridge.ini", layerKeys)) {
        return Fail("could not write the private bridge configuration");
    }

    // The runtime profile: [ofxr] fields plus the OFXR FidelityFX route
    // section, whose multiplier overrides the flat one when present.
    const std::vector<IniKey> profileKeys = {
        {L"ofxr", L"enabled", L"0"},
        {L"ofxr", L"independent_pacing", L"1"},
        {L"ofxr", L"frame_generation", L"0"},
        {L"ofxr", L"backend", L"0"},
        {L"ofxr", L"motion_vectors", L"0"},
        {L"ofxr", L"frame_multiplier", L"2"},
        {L"ofxr", L"ofr_enabled", L"1"},
        {L"ofxr", L"ofr_backend", backend},
        {L"ofxr", L"ofr_scale", scale},
        {L"ofxr", L"ofr_swap", L"0"},
        // OFXR's own FPS overlay: the profile switch is what its runtime
        // applies (it rewrites the layer ini's [overlay] position from it).
        {L"ofxr", L"overlay_enabled", L"0"},
        {L"route.ofxr_fidelityfx", L"frame_multiplier", L"2"},
        {L"route.ofxr_fidelityfx", L"motion_vectors", L"0"},
    };
    std::vector<IniKey> globalKeys = profileKeys;
    globalKeys.push_back({L"ofxr", L"AdvancedMode", L"0"});
    const std::wstring exe = ExecutableName();
    if (exe.empty()) return Fail("could not read the game executable name");
    const std::wstring profiles = folder + L"\\Profiles";
    if (!::CreateDirectoryW(profiles.c_str(), nullptr) &&
        ::GetLastError() != ERROR_ALREADY_EXISTS) {
        return Fail("could not create the private OFXR profile folder");
    }
    if (!WriteKeys(folder + L"\\ofxr-bridge.ini", globalKeys) ||
        !WriteKeys(profiles + L"\\" + exe + L".ini", profileKeys)) {
        return Fail("could not write the private OFXR profile");
    }
    // Read by the layer whenever it opens its profile, so it stays set for the
    // life of the process (process-local; nothing global is touched).
    if (!::SetEnvironmentVariableW(L"OFXR_BRIDGE_PROFILE_DIR", folder.c_str())) {
        return Fail("could not select the private OFXR profile folder");
    }
    return true;
}

XrResult OfxrLayer::CreateInstance(const XrInstanceCreateInfo& base, XrInstance* instance) {
    // An armed tray registers an implicit bridge with the same layer/DLL name.
    // Let only our explicitly selected private layer enter this instance.
    LayerPath implicitBridge;
    if (!implicitBridge.SetValue(L"XRFG_DISABLE_OFXR_BRIDGE", L"1")) {
        Fail("could not suppress the global implicit OFXR bridge for instance creation");
        return XR_ERROR_INITIALIZATION_FAILED;
    }
    const auto& settings = vr12::GetSettings();
    if (!settings.ofxrEnabled.load()) {
        return xrCreateInstance(&base, instance);
    }
    const std::wstring folder = ModuleFile(Folder);
    if (!Prepare(folder)) {
        return xrCreateInstance(&base, instance);
    }

    LayerPath layerPath;
    if (!layerPath.Set(folder)) {
        Fail("could not read/set private XR_API_LAYER_PATH");
        return xrCreateInstance(&base, instance);
    }

    uint32_t count = 0;
    XrResult result = xrEnumerateApiLayerProperties(0, &count, nullptr);
    std::vector<XrApiLayerProperties> layers(count, {XR_TYPE_API_LAYER_PROPERTIES});
    bool discovered = false;
    std::uint32_t version = 0;
    if (XR_SUCCEEDED(result)) {
        result = xrEnumerateApiLayerProperties(count, &count, layers.data());
        if (XR_SUCCEEDED(result)) {
            for (const auto& layer : layers) {
                if (std::strcmp(layer.layerName, Name) != 0) continue;
                version = layer.layerVersion;
                discovered = version >= MinimumVersion;
            }
        }
    }
    if (!discovered) {
        if (version != 0) {
            GVR_ERROR("OFXR: payload is build %u; AER needs OFXR-Bridge 0.4.0 (build %u) or later",
                      version, MinimumVersion);
        }
        Fail("private OFXR-Bridge layer not discovered");
        if (!layerPath.Restore()) return XR_ERROR_INITIALIZATION_FAILED;
        return xrCreateInstance(&base, instance);
    }

    const char* names[] = {Name};
    XrInstanceCreateInfo info = base;
    info.enabledApiLayerCount = 1;
    info.enabledApiLayerNames = names;
    result = xrCreateInstance(&info, instance);
    const bool restored = layerPath.Restore();
    if (!restored || XR_FAILED(result)) {
        Fail("layer instance creation failed");
        if (*instance != XR_NULL_HANDLE) {
            const XrResult destroyed = xrDestroyInstance(*instance);
            if (XR_FAILED(destroyed)) {
                GVR_ERROR("OFXR: failed to clean up layer instance (%d)", static_cast<int>(destroyed));
                return XR_ERROR_INITIALIZATION_FAILED;
            }
            *instance = XR_NULL_HANDLE;
        }
        return restored ? xrCreateInstance(&base, instance) : XR_ERROR_INITIALIZATION_FAILED;
    }

    const auto invalidLayer = [&](const char* operation) {
        Fail(operation);
        const XrResult destroyed = xrDestroyInstance(*instance);
        if (XR_FAILED(destroyed)) {
            GVR_ERROR("OFXR: failed to destroy rejected layer instance (%d)",
                      static_cast<int>(destroyed));
        } else {
            *instance = XR_NULL_HANDLE;
        }
        get_ = nullptr;
        request_ = nullptr;
        enabled_ = false;
        return XR_ERROR_INITIALIZATION_FAILED;
    };
    HMODULE module = ::GetModuleHandleW(kDll);
    wchar_t loadedPath[32768]{};
    const DWORD length = module ? ::GetModuleFileNameW(module, loadedPath, 32768) : 0;
    if (length == 0 || length >= 32768 ||
        ::_wcsicmp(loadedPath, (folder + L"\\" + kDll).c_str()) != 0) {
        GVR_ERROR("OFXR: expected %ls, loaded %ls", (folder + L"\\" + kDll).c_str(),
                  length > 0 && length < 32768 ? loadedPath : L"(not found)");
        return invalidLayer("unexpected loaded bridge path");
    }
    get_ = reinterpret_cast<Get>(::GetProcAddress(module, "OFXR_GetControlSnapshotV1"));
    request_ = reinterpret_cast<RequestFn>(::GetProcAddress(module, "OFXR_RequestControlV1"));
    if (!get_ || !request_) {
        return invalidLayer("required V1 control exports missing");
    }
    status_ = Status::Loaded;
    // Explicitly apply disabled controls before any projection is submitted.
    if (!Request(false)) {
        return invalidLayer("initial control request rejected");
    }
    GVR_INFO("OFXR: private OFXR-Bridge build %u loaded from %ls; AER 2X, flow backend %d, "
             "input scale %d; fresh pairs only", version, Folder,
             settings.ofxrBackend.load(), settings.ofxrScale.load());
    return XR_SUCCESS;
}

// Changes only the enable switch: the generator settings belong to the
// profile written in Prepare (and the in-headset F10 menu).
bool OfxrLayer::Request(bool enabled) {
    if (!request_ || !get_) return false;
    OfxrSnapshot snapshot;
    if (get_(&snapshot) && snapshot.size == sizeof(OfxrSnapshot) && snapshot.version == 1) {
        control_ = snapshot.desired;
        control_.size = sizeof(OfxrControl);
    }
    control_.enabled = enabled ? 1 : 0;
    return request_(&control_) != 0;
}

bool OfxrLayer::Enable(bool enabled) {
    if (!request_) return !enabled;
    if (status_ == Status::Failed && enabled) return false;
    if (enabled == enabled_ && status_ != Status::Failed) return true;
    const bool failed = status_ == Status::Failed;
    if (!Request(enabled)) return Fail("control request rejected");
    enabled_ = enabled;
    if (!failed) status_ = enabled ? Status::Pairing : Status::Loaded;
    GVR_INFO("OFXR: generation %s", enabled ? "requested for fresh stereo pairs" : "bypassed");
    return true;
}

bool OfxrLayer::ReadSnapshot(OfxrSnapshot* snapshot) {
    if (!Loaded()) return false;
    if (!get_(snapshot) || snapshot->version != 1 || snapshot->size != sizeof(OfxrSnapshot)) {
        return Fail("control snapshot ABI mismatch or read failure");
    }

    if (snapshot->errors != 0) {
        GVR_ERROR("OFXR: provider reports %u error(s), last=%d; stopping VR submission",
                  snapshot->errors, snapshot->lastError);
        if (!Enable(false)) return false;
        status_ = Status::Failed;
        return false;
    }
    // OFXR's own runtime can re-apply its profile (first frame, F10 edits),
    // which carries its own enable switch. Ours wins: pairs or bypass.
    if ((snapshot->desired.enabled != 0) != enabled_) {
        GVR_INFO("OFXR: provider switched generation %s; restoring %s",
                 snapshot->desired.enabled ? "on" : "off", enabled_ ? "on" : "off");
        if (!Request(enabled_)) return Fail("control request rejected");
        if (!get_(snapshot)) return Fail("control snapshot read failure");
    }
    return true;
}

bool OfxrLayer::SetDiagnosticLogging(bool enabled) {
    if (!get_) return false;
    using Set = int (*)(int) noexcept;
    HMODULE module = ::GetModuleHandleW(kDll);
    const auto set = reinterpret_cast<Set>(::GetProcAddress(module, "OFXR_SetLoggingSettingV1"));
    if (!set || !set(enabled ? 1 : 0)) {
        GVR_ERROR("OFXR: could not %s diagnostic logging", enabled ? "enable" : "disable");
        return false;
    }
    return true;
}

const char* OfxrLayer::StatusText() const {
    switch (status_) {
        case Status::Off: return "off";
        case Status::Unavailable: return "payload missing in the game's OFXR folder (ordinary rendering)";
        case Status::Loaded: return "loaded, bypassed";
        case Status::Pairing: return "AER 2X, fresh left/right pairs";
        case Status::Failed: return "failed (see forzavr.log)";
    }
    return "unknown";
}

}  // namespace fmvr::xr12
