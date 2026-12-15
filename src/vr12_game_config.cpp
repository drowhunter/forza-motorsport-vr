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
    const HANDLE file = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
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

// False if the file is not there (the game writes it on its first run). The
// first time, the untouched file is kept beside it as *.fmvr-backup.
bool ApplyToConfig(int size) {
    const std::wstring path = ConfigPath();
    std::string text;
    if (path.empty() || !ReadFile(path, &text)) return false;
    const std::wstring backup = path + L".fmvr-backup";
    if (::GetFileAttributesW(backup.c_str()) == INVALID_FILE_ATTRIBUTES) {
        ::CopyFileW(path.c_str(), backup.c_str(), TRUE);
    }
    if (!PatchUserConfig(&text, size)) return true;  // already as wanted
    return WriteFile(path, text);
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

}  // namespace fmvr::vr12
