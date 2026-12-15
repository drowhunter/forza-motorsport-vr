#pragma once

#include "imgui.h"

// "Restart the game?" dialog shown after changing a setting that only applies
// at startup. Shared by the games' ImGui overlays.
namespace fmvr::restart {

enum class Choice { None, Restart, NotYet };

// Opens the dialog on the next Draw call. `setting` names what changed, e.g.
// "Render mode"; it must outlive the dialog (a string literal).
void Prompt(const char* setting);
bool IsOpen();

// Call inside the main menu window, just before ImGui::End(): records the
// window's area so it can be dimmed while the dialog is open.
void DimCurrentWindow();

// Call once per frame after the main menu window has ended. Draws the dialog
// centred on `centre` and returns the button pressed this frame.
Choice Draw(const ImVec2& centre);

// Starts a hidden helper that waits for this process to exit and then starts
// the game again through Steam, then ends this process. Returns false, and
// keeps the game running, if the helper could not be started.
// Relaunches through Steam (steam://rungameid/<id>) or, with packageApp set,
// through the shell's AppsFolder entry of a Store / Game Pass package.
bool RestartGame(unsigned steamAppId, const wchar_t* packageApp = nullptr);

}  // namespace fmvr::restart
