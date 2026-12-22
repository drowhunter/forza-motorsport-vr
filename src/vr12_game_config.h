#pragma once

namespace fmvr::vr12 {

// Forza Motorsport's own graphics settings, in UserConfigSelections under
// %LOCALAPPDATA%\Microsoft.ForzaMotorsport (forza_user_config.h). Rewritten
// before the game reads it, as GRID Legends' hardware_settings_config.xml was:
// motion blur off always; with a render size, windowed at size x size.
// Takes effect at the game's next start.
bool ApplyRenderSize(int size);

// From DllMain, before the game reads its config. Loads forzavr.ini.
void ApplyGameConfigAtStartup();

// What ApplyGameConfigAtStartup did; the log is not open yet when it runs.
void LogStartupConfig();

// Logs the settings that affect the frame rate whenever the game has
// rewritten the file. Call about once a second, not from the game's threads.
void PollGameConfig();

}  // namespace fmvr::vr12
