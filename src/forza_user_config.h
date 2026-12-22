#pragma once

// Text edits to Forza Motorsport's settings file,
// %LOCALAPPDATA%\Microsoft.ForzaMotorsport\User_SteamLocalStorageDirectory\
// ConnectedStorage\ForzaUserConfigSelections\UserConfigSelections (plain XML,
// docs/ENGINE-NOTES.md, "Game settings"). Header-only so the unit test can use
// it without the game.

#include <string>

namespace fmvr::vr12 {

// Sets value="..." on the first element that starts with `prefix` (for
// example `<Fullscreen ` or `<option id="IDS_TAA_Label" `). False if there is
// no such element.
inline bool SetXmlValue(std::string* text, const std::string& prefix, const std::string& value) {
    const size_t tag = text->find(prefix);
    if (tag == std::string::npos) return false;
    const size_t end = text->find('>', tag);
    const std::string key = "value=\"";
    const size_t at = text->find(key, tag);
    if (end == std::string::npos || at == std::string::npos || at > end) return false;
    const size_t begin = at + key.size();
    const size_t close = text->find('"', begin);
    if (close == std::string::npos || close > end) return false;
    text->replace(begin, close - begin, value);
    return true;
}

// The value of an <option> element, or "(missing)".
inline std::string GetOption(const std::string& text, const char* id) {
    const size_t tag = text.find(std::string("<option id=\"") + id + "\" ");
    if (tag == std::string::npos) return "(missing)";
    const size_t end = text.find('>', tag);
    const std::string key = "value=\"";
    const size_t at = text.find(key, tag);
    if (end == std::string::npos || at == std::string::npos || at > end) return "(missing)";
    const size_t begin = at + key.size();
    const size_t close = text.find('"', begin);
    if (close == std::string::npos || close > end) return "(missing)";
    return text.substr(begin, close - begin);
}

inline bool SetOption(std::string* text, const char* id, const std::string& value) {
    return SetXmlValue(text, std::string("<option id=\"") + id + "\" ", value);
}

// What the mod needs from the game's settings. `size` 0 leaves the file
// alone. Returns whether anything changed.
inline bool PatchUserConfig(std::string* text, int size) {
    if (size == 0) return false;
    const std::string before = *text;
    {
        // Windowed: the game then renders at its window's size, which the
        // overlay sets for the headset (docs/DECISIONS.md 13). The resolution
        // entry is ignored in windowed mode ("Native window resolution") and
        // is written only to keep the file consistent.
        const std::string side = std::to_string(size);
        SetXmlValue(text, "<Fullscreen ", "0");
        SetOption(text, "IDS_Fullscreen_Label", "IDS_Off");
        SetOption(text, "IDS_Resolution_Label", side + "x" + side);
    }
    // Motion blur smears between frames that belong to different eyes. The
    // value name IDS_Off is the one the other on/off options use (not yet
    // seen accepted by the game for these two).
    SetOption(text, "IDS_MotionBlurQuality_Label", "IDS_Off");
    SetOption(text, "IDS_MotionBlurInCockpit_Label", "IDS_Off");
    // Ray tracing costs frame time the headset needs; a frame-rate target
    // caps the game below the headset's refresh (value names as the game
    // writes them).
    SetOption(text, "IDS_RaytracingQuality_Label", "IDS_Off");
    SetOption(text, "IDS_Framerate_Label", "IDS_FramerateUnlocked");
    return *text != before;
}

}  // namespace fmvr::vr12
