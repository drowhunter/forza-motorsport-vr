#pragma once

namespace fmvr::vr12 {

// Forza Motorsport's own graphics settings (v-sync, frame cap, motion blur,
// resolution). Unlike GRID Legends, where the mod rewrote
// hardware_settings_config.xml before the game read it, the location and
// format of Forza Motorsport's settings are not yet measured (docs/
// ENGINE-NOTES.md, "Game settings"). Until they are, these do nothing but log,
// and the user sets the game's options by hand (README).
bool ApplyRenderSize(int size);

// From DllMain, before the game reads its config. Loads forzavr.ini.
void ApplyGameConfigAtStartup();

}  // namespace fmvr::vr12
