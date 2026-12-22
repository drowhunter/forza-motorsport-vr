#include "vr12_settings.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cmath>

#include "common/util/log.h"
#include "common/util/paths.h"
#include "vr12_game.h"

namespace fmvr::vr12 {
namespace {

const wchar_t kFileName[] = L"forzavr.ini";

struct Entry {
    const char* key;
    std::atomic<float>* value;
    float minimum;
    float maximum;
};

}  // namespace

Settings& GetSettings() {
    static Settings settings;
    return settings;
}

const char* FrameGenerationName(int mode) {
    switch (mode) {
        case kFrameGenOff: return "off";
        case kFrameGenAfw: return "afw";
        case kFrameGenOfxrAer: return "ofxr_aer";
    }
    return nullptr;
}

bool AfwSupportedGame() { return CurrentGame().steamAppId == 2440510; }

void SetFrameGeneration(int mode) {
    Settings& s = GetSettings();
    if (FrameGenerationName(mode) == nullptr) mode = kFrameGenOff;
    if (mode == kFrameGenAfw && !AfwSupportedGame()) mode = kFrameGenOff;
    s.frameGeneration.store(mode);
    s.afwEnabled.store(mode == kFrameGenAfw && !s.ofxrEnabled.load());
}

void LoadSettings() {
    Settings& s = GetSettings();
    const Entry entries[] = {{"units_per_metre", &s.unitsPerMetre, 0.1f, 10.0f},
                             {"fov_scale", &s.fovScale, 0.3f, 1.5f},
                             {"screen_distance", &s.screenDistance, 0.5f, 10.0f},
                             {"screen_width", &s.screenWidth, 0.5f, 10.0f},
                             {"menu_scale", &s.menuScale, 0.3f, 3.0f},
                             {"seat_x", &s.seatX, -2.0f, 2.0f},
                             {"seat_y", &s.seatY, -2.0f, 2.0f},
                             {"seat_z", &s.seatZ, -2.0f, 2.0f},
                             {"hud_distance", &s.hudDistance, 0.3f, 10.0f},
                             {"hud_width", &s.hudWidth, 0.2f, 10.0f},
                             {"hud_height", &s.hudHeight, -2.0f, 2.0f},
                             {"headset_fov_h", &s.headsetFovH, 0.0f, 180.0f},
                             {"headset_fov_v", &s.headsetFovV, 0.0f, 180.0f}};

    FILE* file = nullptr;
    if (_wfopen_s(&file, ModuleFile(kFileName).c_str(), L"r") != 0 || file == nullptr) {
        return;  // first run: defaults
    }
    bool sawMixedReality = false;
    int frameGeneration = -1;      // from frame_generation
    int legacyFrameGeneration = -1;  // from afw_enabled / ofxr_enabled
    bool currentShortcuts = false;
    int menuShortcutVersion = 0;
    char line[128];
    while (std::fgets(line, sizeof(line), file) != nullptr) {
        unsigned colour = 0;
        if (sscanf_s(line, " background_colour = #%x", &colour) == 1) {
            s.backgroundColour.store(colour & 0xFFFFFF);
            continue;
        }
        char key[64]{};
        char word[32]{};
        if (sscanf_s(line, " frame_generation = %31[A-Za-z_]", word,
                     static_cast<unsigned>(sizeof(word))) == 1) {
            int mode = -1;
            for (int candidate = kFrameGenOff; candidate <= kFrameGenOfxrAer; ++candidate) {
                if (std::strcmp(word, FrameGenerationName(candidate)) == 0) mode = candidate;
            }
            if (mode < 0) {
                GVR_WARN("invalid frame_generation '%s': expected off, afw or ofxr_aer", word);
            } else {
                frameGeneration = mode;
            }
            continue;
        }
        float value = 0.0f;
        if (sscanf_s(line, " %63[^= ] = %f", key, static_cast<unsigned>(sizeof(key)), &value) != 2) {
            if (std::strncmp(key, "ofxr_", 5) == 0) {
                GVR_WARN("malformed OFXR setting: %s", key);
            }
            continue;
        }
        if (std::strncmp(key, "ofxr_", 5) == 0) {
            char trailing = 0;
            if (sscanf_s(line, " %63[^= ] = %f %c", key, static_cast<unsigned>(sizeof(key)),
                         &value, &trailing, 1u) == 3 && trailing != '#' && trailing != ';') {
                GVR_WARN("invalid OFXR setting value: %s", key);
                continue;
            }
        }
        const struct {
            const char* name;
            std::atomic<int>* value;
            int maximum;
        } ofxrOptions[] = {{"ofxr_backend", &s.ofxrBackend, 1},
                           {"ofxr_scale", &s.ofxrScale, 3}};
        // Before frame_generation: ofxr_enabled (V438 test builds) and afw_enabled.
        if (std::strcmp(key, "ofxr_enabled") == 0) {
            if (value == 1.0f) {
                legacyFrameGeneration = kFrameGenOfxrAer;
            } else if (value != 0.0f) {
                GVR_WARN("invalid ofxr_enabled: expected 0 or 1; ignored");
            }
        }
        if (std::strcmp(key, "centre_view") == 0) {
            if (value == 0.0f || value == 1.0f) {
                s.centreView.store(value == 1.0f);
            } else {
                GVR_WARN("invalid centre_view: expected 0 or 1; keeping prior value");
            }
        }
        if (std::strcmp(key, "present_tearing") == 0) {
            s.presentTearing.store(value != 0.0f);
        }
        if (std::strcmp(key, "uncap_frame_rate") == 0) {
            s.uncapFrameRate.store(value != 0.0f);
        }
        if (std::strcmp(key, "ofxr_diagnostics") == 0) {
            if (value == 0.0f || value == 1.0f) {
                s.ofxrDiagnostics.store(value == 1.0f);
            } else {
                GVR_WARN("invalid ofxr_diagnostics: expected 0 or 1; keeping prior value");
            }
        }
        for (const auto& option : ofxrOptions) {
            if (std::strcmp(key, option.name) == 0) {
                if (std::isfinite(value) && value >= 0 && value <= option.maximum &&
                    std::floor(value) == value) {
                    option.value->store(static_cast<int>(value));
                } else {
                    GVR_WARN("invalid %s: expected integer 0..%d; keeping prior value",
                             key, option.maximum);
                }
            }
        }
        for (const Entry& entry : entries) {
            if (std::strcmp(key, entry.key) == 0) {
                entry.value->store(std::clamp(value, entry.minimum, entry.maximum));
            }
        }
        if (std::strcmp(key, "show_stats") == 0) {
            s.showStats.store(value != 0.0f);
        }
        if (std::strcmp(key, "render_size") == 0) {
            s.renderSize.store(std::clamp(static_cast<int>(value), 0, 8192));
        }
        if (std::strcmp(key, "render_mode") == 0) {
            s.renderMode.store(value != 0.0f ? 1 : 0);
        }
        if (std::strcmp(key, "afw_enabled") == 0 && std::isfinite(value) && value != 0.0f &&
            legacyFrameGeneration < 0) {
            legacyFrameGeneration = kFrameGenAfw;
        }
        if (std::strcmp(key, "afw_near") == 0 && std::isfinite(value)) {
            s.afwNear.store(std::clamp(value, 0.0f, 2.0f));
        }
        if (std::strcmp(key, "afw_mode") == 0 && std::isfinite(value)) {
            s.afwMode.store(std::clamp(static_cast<int>(value), 1, 3));
        }
        if (std::strcmp(key, "shortcut_version") == 0) currentShortcuts = value >= 1;
        if (std::strcmp(key, "menu_shortcut_version") == 0) menuShortcutVersion = static_cast<int>(value);
        if (std::strcmp(key, "mirror_desktop") == 0) {
            s.mirrorDesktop.store(value != 0.0f);
        }
        if (std::strcmp(key, "run_unfocused") == 0) {
            s.runUnfocused.store(value != 0.0f);
        }
        if (std::strcmp(key, "window_size") == 0) {
            s.windowSize.store(std::clamp(static_cast<int>(value), 0, 8192));
        }
        const struct {
            const char* name;
            std::atomic<int>* value;
        } keys[] = {{"key_menu", &s.keyMenu},
                    {"key_recentre", &s.keyRecentre},
                    {"key_set_centre", &s.keySetCentre},
                    {"key_reset_centre", &s.keyResetCentre},
                    {"key_toggle_hud", &s.keyToggleHud},
                    {"key_picture", &s.keyPicture},
                    {"key_seat_up", &s.keySeatUp},
                    {"key_seat_down", &s.keySeatDown},
                    {"key_seat_right", &s.keySeatRight},
                    {"key_seat_left", &s.keySeatLeft},
                    {"key_seat_forward", &s.keySeatForward},
                    {"key_seat_back", &s.keySeatBack}};
        for (const auto& entry : keys) {
            if (std::strcmp(key, entry.name) == 0) {
                // Low byte: the key; 0x100 Ctrl, 0x200 Alt, 0x400 Shift.
                entry.value->store(std::clamp(static_cast<int>(value), 0, 0x7FE));
            }
        }
        if (std::strcmp(key, "pad_opens_menu") == 0) {
            s.padOpensMenu.store(value != 0.0f);
        }
        if (std::strcmp(key, "pad_hold_centres") == 0) {
            s.padHoldCentres.store(value != 0.0f);
        }
        if (std::strcmp(key, "pad_hold_toggles_hud") == 0) {
            s.padHoldTogglesHud.store(value != 0.0f);
        }
        if (std::strcmp(key, "recentre_on_start") == 0) {
            s.recentreOnStart.store(value != 0.0f);
        }
        if (std::strcmp(key, "mixed_reality") == 0) {
            s.mixedReality.store(value != 0.0f);
            sawMixedReality = true;
        }
        if (std::strcmp(key, "block_input") == 0) {
            s.blockInput.store(value != 0.0f);
        }
        if (std::strcmp(key, "log") == 0) {
            s.logEnabled.store(value != 0.0f);
        }
        if (std::strcmp(key, "dev_keys") == 0) {
            s.devKeys.store(value != 0.0f);
        }
        if (std::strcmp(key, "dlss_guides") == 0) {
            s.dlssGuides.store(value != 0.0f);
        }
        if (std::strcmp(key, "mute_debug_output") == 0) {
            s.muteDebugOutput.store(value != 0.0f);
        }
        if (std::strcmp(key, "virtual_window") == 0) {
            s.virtualWindow.store(value != 0.0f);
        }
        if (std::strcmp(key, "monitor_spoof_mask") == 0) {
            s.monitorSpoofMask.store(static_cast<int>(value));
        }
        if (std::strcmp(key, "monitor_spoof") == 0) {
            s.monitorSpoof.store(value != 0.0f);
        }
        if (std::strcmp(key, "resize_hook") == 0) {
            s.resizeHook.store(value != 0.0f);
        }
        if (std::strcmp(key, "pause_screen") == 0) {
            s.pauseScreen.store(value != 0.0f);
        }
        if (std::strcmp(key, "pad_block_test") == 0) {
            s.padBlockTest.store(value != 0.0f);
        }
        if (std::strcmp(key, "input_hook") == 0) {
            s.inputHook.store(value != 0.0f);
        }
        if (std::strcmp(key, "start_xr") == 0) {
            s.startXr.store(value != 0.0f);
        }
        if (std::strcmp(key, "frame_diagnostics") == 0) {
            s.frameDiagnostics.store(value != 0.0f);
        }
        if (std::strcmp(key, "camera_cockpit_only") == 0) {
            s.cockpitOnly.store(value != 0.0f);
        }
        if (std::strcmp(key, "match_fov") == 0) {
            s.matchFov.store(value != 0.0f);
        }
        if (std::strcmp(key, "camera_seam") == 0) {
            s.cameraSeam.store(value != 0.0f);
        }
        if (std::strcmp(key, "camera_probe") == 0) {
            s.cameraProbe.store(std::clamp(static_cast<int>(value), 0, 45));
        }
        if (std::strcmp(key, "hud_mode") == 0) {
            s.hudMode.store(std::clamp(static_cast<int>(value), 0, 2));
        }
        if (std::strcmp(key, "hud_shown_mode") == 0) {
            s.hudShownMode.store(std::clamp(static_cast<int>(value), 0, 1));
        }
    }
    std::fclose(file);
    const int mode = frameGeneration >= 0 ? frameGeneration
                     : legacyFrameGeneration >= 0 ? legacyFrameGeneration : kFrameGenOff;
    // The OpenXR layer is chosen once, at instance creation, from this value.
    s.ofxrEnabled.store(mode == kFrameGenOfxrAer);
    SetFrameGeneration(mode);
    // Old defaults: Insert (version 0), then F10 (version 1), which OFXR's
    // own menu also uses.
    if ((menuShortcutVersion < 1 && s.keyMenu.load() == VK_INSERT) ||
        (menuShortcutVersion < 2 && s.keyMenu.load() == VK_F10)) {
        s.keyMenu.store(VK_F4);
        GVR_INFO("settings: migrated the default menu shortcut to F4");
    }
    if (!currentShortcuts) {
        s.keyRecentre.store(0x74);
        s.keySetCentre.store(0x75);
        s.keyResetCentre.store(0x76);
        s.keyToggleHud.store(0x77);
        if (s.keyMenu.load() >= 0x74 && s.keyMenu.load() <= 0x77)
            s.keyMenu.store(VK_F4);  // clear of F5-F8, OptiScaler's Insert and OFXR's F10.
        GVR_INFO("settings: migrated shortcuts to F5/F6/F7/F8; save to keep custom bindings");
    }
    // A settings file from before the switch existed: a colour that was set
    // was in use.
    if (!sawMixedReality && s.backgroundColour.load() != 0) {
        s.mixedReality.store(true);
    }
    GVR_INFO("settings loaded: units/metre %.3f, fov scale %.3f, screen %.2f m wide at %.2f m",
             s.unitsPerMetre.load(), s.fovScale.load(), s.screenWidth.load(),
             s.screenDistance.load());
}

bool SaveSettings() {
    const Settings& s = GetSettings();
    FILE* file = nullptr;
    if (_wfopen_s(&file, ModuleFile(kFileName).c_str(), L"w") != 0 || file == nullptr) {
        GVR_WARN("could not write forzavr.ini");
        return false;
    }
    std::fprintf(file, "units_per_metre = %.4f\n", s.unitsPerMetre.load());
    std::fprintf(file, "fov_scale = %.4f\n", s.fovScale.load());
    std::fprintf(file, "screen_distance = %.3f\n", s.screenDistance.load());
    std::fprintf(file, "headset_fov_h = %.2f\n", s.headsetFovH.load());
    std::fprintf(file, "headset_fov_v = %.2f\n", s.headsetFovV.load());
    std::fprintf(file, "screen_width = %.3f\n", s.screenWidth.load());
    std::fprintf(file, "seat_x = %.4f\n", s.seatX.load());
    std::fprintf(file, "seat_y = %.4f\n", s.seatY.load());
    std::fprintf(file, "seat_z = %.4f\n", s.seatZ.load());
    std::fprintf(file, "show_stats = %d\n", s.showStats.load() ? 1 : 0);
    std::fprintf(file, "menu_scale = %.3f\n", s.menuScale.load());
    std::fprintf(file, "render_size = %d\n", s.renderSize.load());
    std::fprintf(file, "centre_view = %d\n", s.centreView.load() ? 1 : 0);
    std::fprintf(file, "render_mode = %d\n", s.renderMode.load());
    {
        const char* mode = FrameGenerationName(s.frameGeneration.load());
        std::fprintf(file, "frame_generation = %s\n", mode ? mode : "off");
    }
    std::fprintf(file, "afw_mode = %d\n", s.afwMode.load());
    std::fprintf(file, "afw_near = %.3f\n", s.afwNear.load());
    std::fprintf(file, "present_tearing = %d\n", s.presentTearing.load() ? 1 : 0);
    std::fprintf(file, "uncap_frame_rate = %d\n", s.uncapFrameRate.load() ? 1 : 0);
    std::fprintf(file, "ofxr_diagnostics = %d\n", s.ofxrDiagnostics.load() ? 1 : 0);
    std::fprintf(file, "ofxr_backend = %d\n", s.ofxrBackend.load());
    std::fprintf(file, "ofxr_scale = %d\n", s.ofxrScale.load());
    std::fprintf(file, "mirror_desktop = %d\n", s.mirrorDesktop.load() ? 1 : 0);
    std::fprintf(file, "run_unfocused = %d\n", s.runUnfocused.load() ? 1 : 0);
    std::fprintf(file, "window_size = %d\n", s.windowSize.load());
    std::fprintf(file, "virtual_window = %d\n", s.virtualWindow.load() ? 1 : 0);
    std::fprintf(file, "key_menu = %d\n", s.keyMenu.load());
    std::fprintf(file, "menu_shortcut_version = 2\n");
    std::fprintf(file, "key_recentre = %d\n", s.keyRecentre.load());
    std::fprintf(file, "shortcut_version = 1\n");
    std::fprintf(file, "key_set_centre = %d\n", s.keySetCentre.load());
    std::fprintf(file, "key_reset_centre = %d\n", s.keyResetCentre.load());
    std::fprintf(file, "key_toggle_hud = %d\n", s.keyToggleHud.load());
    std::fprintf(file, "key_picture = %d\n", s.keyPicture.load());
    std::fprintf(file, "key_seat_up = %d\n", s.keySeatUp.load());
    std::fprintf(file, "key_seat_down = %d\n", s.keySeatDown.load());
    std::fprintf(file, "key_seat_right = %d\n", s.keySeatRight.load());
    std::fprintf(file, "key_seat_left = %d\n", s.keySeatLeft.load());
    std::fprintf(file, "key_seat_forward = %d\n", s.keySeatForward.load());
    std::fprintf(file, "key_seat_back = %d\n", s.keySeatBack.load());
    std::fprintf(file, "pad_opens_menu = %d\n", s.padOpensMenu.load() ? 1 : 0);
    std::fprintf(file, "pad_hold_centres = %d\n", s.padHoldCentres.load() ? 1 : 0);
    std::fprintf(file, "pad_hold_toggles_hud = %d\n", s.padHoldTogglesHud.load() ? 1 : 0);
    std::fprintf(file, "recentre_on_start = %d\n", s.recentreOnStart.load() ? 1 : 0);
    std::fprintf(file, "block_input = %d\n", s.blockInput.load() ? 1 : 0);
    std::fprintf(file, "log = %d\n", s.logEnabled.load() ? 1 : 0);
    std::fprintf(file, "dev_keys = %d\n", s.devKeys.load() ? 1 : 0);
    if (s.cameraProbe.load() != 0) {
        std::fprintf(file, "camera_probe = %d\n", s.cameraProbe.load());
    }
    std::fprintf(file, "mixed_reality = %d\n", s.mixedReality.load() ? 1 : 0);
    std::fprintf(file, "background_colour = #%06X\n", s.backgroundColour.load());
    std::fprintf(file, "hud_mode = %d\n", s.hudMode.load());
    std::fprintf(file, "hud_shown_mode = %d\n", s.hudShownMode.load());
    std::fprintf(file, "hud_distance = %.3f\n", s.hudDistance.load());
    std::fprintf(file, "hud_width = %.3f\n", s.hudWidth.load());
    std::fprintf(file, "hud_height = %.3f\n", s.hudHeight.load());
    const bool writeFailed = std::ferror(file) != 0;
    const bool closeFailed = std::fclose(file) != 0;
    if (writeFailed || closeFailed) {
        GVR_WARN("could not finish writing forzavr.ini");
        return false;
    }
    return true;
}

}  // namespace fmvr::vr12
