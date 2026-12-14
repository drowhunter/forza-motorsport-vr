#pragma once

#include <cwchar>
#include <string>

#include "common/util/paths.h"

namespace fmvr::vr12 {

// The one game this mod targets: Forza Motorsport (2023), in its Steam and
// Xbox / PC Game Pass editions (same game build, different executable and
// launcher). Kept as a profile so the GridLegendsVR-derived code that asks
// "which game is this?" keeps one place to ask. steamAppId names the game
// for both editions.
enum class Edition { Steam, GamePass };

struct GameProfile {
    unsigned steamAppId;
    const wchar_t* exeName;
    const wchar_t* displayName;
    Edition edition;
};

inline constexpr unsigned kForzaMotorsportAppId = 2440510;
inline constexpr const wchar_t* kSteamExe = L"forza_steamworks_release_final.exe";
inline constexpr const wchar_t* kGamePassExe = L"forza_gaming.desktop.x64_release_final.exe";
// Game Pass: the package's application, for relaunching it from the shell.
inline constexpr const wchar_t* kGamePassApp =
    L"Microsoft.ForzaMotorsport_8wekyb3d8bbwe!ReleaseFinal";

inline const GameProfile& CurrentGame() {
    static const GameProfile steam{kForzaMotorsportAppId, kSteamExe, L"Forza Motorsport",
                                   Edition::Steam};
    static const GameProfile gamePass{kForzaMotorsportAppId, kGamePassExe,
                                      L"Forza Motorsport (Game Pass)", Edition::GamePass};
    static const bool isGamePass = ::_wcsicmp(ProcessName().c_str(), kGamePassExe) == 0;
    return isGamePass ? gamePass : steam;
}

// True when the host process is a Forza Motorsport executable (and not a
// helper such as a crash reporter that happens to load dxgi.dll from the
// game folder).
inline bool IsGameProcess() {
    const std::wstring name = ProcessName();
    return ::_wcsicmp(name.c_str(), kSteamExe) == 0 ||
           ::_wcsicmp(name.c_str(), kGamePassExe) == 0;
}

}  // namespace fmvr::vr12
