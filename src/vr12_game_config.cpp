#include "vr12_game_config.h"

#include <windows.h>

#include <string>

#include "common/util/log.h"
#include "forza_user_config.h"
#include "vr12_game.h"
#include "vr12_settings.h"

namespace fmvr::vr12 {
namespace {

// Below %LOCALAPPDATA%. The Game Pass copy keeps the same file in its package
// data (which Windows may redirect to the game's drive, e.g. D:\\WpSystem).
constexpr wchar_t kSteamConfigRelative[] =
    L"\\Microsoft.ForzaMotorsport\\User_SteamLocalStorageDirectory\\ConnectedStorage\\"
    L"ForzaUserConfigSelections\\UserConfigSelections";
constexpr wchar_t kGamePassConfigRelative[] =
    L"\\Packages\\Microsoft.ForzaMotorsport_8wekyb3d8bbwe\\LocalCache\\Local\\"
    L"User_GamingLocalStorageDirectory\\ConnectedStorage\\ForzaUserConfigSelections\\"
    L"UserConfigSelections";

bool ReadFile(const std::wstring& path, std::string* out) {
    const HANDLE file = ::CreateFileW(path.c_str(), GENERIC_READ,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    const DWORD size = ::GetFileSize(file, nullptr);
    bool ok = size != INVALID_FILE_SIZE;
    if (ok) {
        out->resize(size);
        DWORD read = 0;
        ok = ::ReadFile(file, out->data(), size, &read, nullptr) && read == size;
    }
    ::CloseHandle(file);
    return ok;
}

bool WriteFile(const std::wstring& path, const std::string& text) {
    const HANDLE file = ::CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = ::WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written,
                                nullptr) &&
                    written == text.size();
    ::CloseHandle(file);
    return ok;
}

// %LOCALAPPDATA% without shell/COM calls (DllMain holds the loader lock).
std::wstring ConfigPath() {
    const wchar_t* key =
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\User Shell Folders";
    const DWORD flags = RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ;
    DWORD bytes = 0;
    if (::RegGetValueW(HKEY_CURRENT_USER, key, L"Local AppData", flags, nullptr, nullptr,
                       &bytes) != ERROR_SUCCESS || bytes < sizeof(wchar_t)) {
        return {};
    }
    std::wstring local(bytes / sizeof(wchar_t), L'\0');
    if (::RegGetValueW(HKEY_CURRENT_USER, key, L"Local AppData", flags, nullptr, local.data(),
                       &bytes) != ERROR_SUCCESS || local[0] == L'\0') {
        return {};
    }
    return std::wstring(local.c_str()) + (CurrentGame().edition == Edition::GamePass
                                                  ? kGamePassConfigRelative
                                                  : kSteamConfigRelative);
}

// Written in DllMain, read once by the init thread, for the log.
struct StartupResult {
    std::string outcome = "not run";
    std::string framerateBefore;
    DWORD error = 0;
};
StartupResult g_startup;

// False if the file is not there (the game writes it on its first run). The
// first time, the untouched file is kept beside it as *.fmvr-backup.
bool ApplyToConfig(int size) {
    const std::wstring path = ConfigPath();
    std::string text;
    g_startup = {};
    if (path.empty() || !ReadFile(path, &text)) {
        g_startup.error = ::GetLastError();
        g_startup.outcome = "settings file not readable";
        return false;
    }
    g_startup.framerateBefore = GetOption(text, "IDS_Framerate_Label");
    const std::wstring backup = path + L".fmvr-backup";
    if (::GetFileAttributesW(backup.c_str()) == INVALID_FILE_ATTRIBUTES) {
        ::CopyFileW(path.c_str(), backup.c_str(), TRUE);
    }
    if (!PatchUserConfig(&text, size)) {
        g_startup.outcome = size == 0 ? "left alone (render_size = 0)" : "already as wanted";
        return true;
    }
    if (!WriteFile(path, text)) {
        g_startup.error = ::GetLastError();
        g_startup.outcome = "could not write the settings file";
        return false;
    }
    g_startup.outcome = "updated";
    return true;
}

}  // namespace

bool ApplyRenderSize(int size) {
    if (size < 720 || size > 8192) return false;
    if (ApplyToConfig(size)) {
        GVR_INFO("game config: render resolution set to %d x %d (windowed)", size, size);
        return true;
    }
    GVR_WARN("game config: could not set the render resolution in UserConfigSelections");
    return false;
}

void ApplyGameConfigAtStartup() {
    LoadSettings();
    ApplyToConfig(GetSettings().renderSize.load());
}

void LogStartupConfig() {
    GVR_INFO("game config: at startup: %s (error %lu); frame-rate target was %s",
             g_startup.outcome.c_str(), g_startup.error,
             g_startup.framerateBefore.empty() ? "unknown" : g_startup.framerateBefore.c_str());
}

void PollGameConfig() {
    static const std::wstring path = ConfigPath();
    static FILETIME seen{};
    static std::string last;
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (path.empty() || !::GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) return;
    if (::CompareFileTime(&data.ftLastWriteTime, &seen) == 0) return;
    std::string text;
    if (!ReadFile(path, &text) || text.empty()) return;  // being written: try again
    seen = data.ftLastWriteTime;
    std::string now;
    for (const char* id : {"IDS_Framerate_Label", "IDS_Fullscreen_Label", "IDS_Resolution_Label",
                           "IDS_DLSSMode_Label", "IDS_FSR2Mode_Label",
                           "IDS_RaytracingQuality_Label"}) {
        now += std::string(now.empty() ? "" : ", ") + id + "=" + GetOption(text, id);
    }
    if (now == last) return;
    last = now;
    GVR_INFO("game config: file now has %s", now.c_str());
}

}  // namespace fmvr::vr12
