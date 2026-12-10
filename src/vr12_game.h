#pragma once

#include <cwchar>
#include <string>

#include "common/util/paths.h"

namespace fmvr::vr12 {

// The one game this mod targets: Forza Motorsport (2023), Steam edition.
// Kept as a profile so the GridLegendsVR-derived code that asks "which game
// is this?" keeps one place to ask.
struct GameProfile {
    unsigned steamAppId;
    const wchar_t* exeName;
    const wchar_t* displayName;
};

inline constexpr unsigned kForzaMotorsportAppId = 2440510;

inline const GameProfile& CurrentGame() {
    static const GameProfile forza{kForzaMotorsportAppId,
                                   L"forza_steamworks_release_final.exe",
                                   L"Forza Motorsport"};
    return forza;
}

// True when the host process is the Forza Motorsport executable (and not a
// helper such as a crash reporter that happens to load dxgi.dll from the
// game folder).
inline bool IsGameProcess() {
    return ::_wcsicmp(ProcessName().c_str(), CurrentGame().exeName) == 0;
}

}  // namespace fmvr::vr12
