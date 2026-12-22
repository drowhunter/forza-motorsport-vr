#include <cstdio>
#include <stdexcept>
#include <string>

#include "forza_user_config.h"

void Require(bool condition, const char* what) {
    if (!condition) throw std::runtime_error(what);
}

int main() {
    using fmvr::vr12::PatchUserConfig;
    const std::string original =
        "<UserConfig Version=\"2\">\r\n  <settings>\r\n"
        "    <Fullscreen value=\"1\"/>\r\n    <ShowFramerate value=\"0\"/>\r\n  </settings>\r\n"
        "  <selections Version=\"5\">\r\n"
        "    <option id=\"IDS_Fullscreen_Label\" value=\"IDS_On\"/>\r\n"
        "    <option id=\"IDS_Resolution_Label\" value=\"1920x1080\"/>\r\n"
        "    <option id=\"IDS_ResolutionScale_Label\" value=\"IDS_ResolutionScale_100PERCENT\"/>\r\n"
        "    <option id=\"IDS_MotionBlurQuality_Label\" value=\"IDS_Dynamic\"/>\r\n"
        "    <option id=\"IDS_MotionBlurInCockpit_Label\" value=\"IDS_Dynamic\"/>\r\n"
        "    <option id=\"IDS_RaytracingQuality_Label\" value=\"IDS_High\"/>\r\n"
        "    <option id=\"IDS_Framerate_Label\" value=\"IDS_Framerate60\"/>\r\n"
        "  </selections>\r\n</UserConfig>\r\n";

    using fmvr::vr12::GetOption;
    Require(GetOption(original, "IDS_Framerate_Label") == "IDS_Framerate60", "read an option");
    Require(GetOption(original, "IDS_NotThere_Label") == "(missing)", "missing option");
    Require(GetOption("<option id=\"IDS_A\" />\n<option id=\"IDS_B\" value=\"x\"/>", "IDS_A") ==
                "(missing)",
            "never reads the next element's value");

    std::string text = original;
    Require(PatchUserConfig(&text, 2880), "first patch changes the file");
    Require(text.find("<Fullscreen value=\"0\"/>") != std::string::npos, "windowed");
    Require(text.find("\"IDS_Fullscreen_Label\" value=\"IDS_Off\"") != std::string::npos,
            "windowed option");
    Require(text.find("\"IDS_Resolution_Label\" value=\"2880x2880\"") != std::string::npos,
            "square resolution");
    Require(text.find("IDS_ResolutionScale_100PERCENT") != std::string::npos,
            "resolution scale untouched");
    Require(text.find("\"IDS_MotionBlurQuality_Label\" value=\"IDS_Off\"") != std::string::npos,
            "motion blur off");
    Require(text.find("\"IDS_MotionBlurInCockpit_Label\" value=\"IDS_Off\"") != std::string::npos,
            "cockpit motion blur off");
    Require(text.find("\"IDS_RaytracingQuality_Label\" value=\"IDS_Off\"") != std::string::npos,
            "ray tracing off");
    Require(text.find("\"IDS_Framerate_Label\" value=\"IDS_FramerateUnlocked\"") !=
                std::string::npos,
            "frame rate unlocked");
    Require(text.find("<ShowFramerate value=\"0\"/>") != std::string::npos, "others untouched");
    Require(!PatchUserConfig(&text, 2880), "second patch is a no-op");

    std::string untouched = original;
    Require(!PatchUserConfig(&untouched, 0), "size 0 changes nothing");
    Require(untouched.find("\"IDS_Resolution_Label\" value=\"1920x1080\"") != std::string::npos,
            "size 0 leaves the resolution");
    Require(untouched.find("<Fullscreen value=\"1\"/>") != std::string::npos,
            "size 0 leaves fullscreen");

    std::string empty;
    Require(!PatchUserConfig(&empty, 2880), "empty text unchanged");
    std::puts("Forza user config regressions passed");
}
