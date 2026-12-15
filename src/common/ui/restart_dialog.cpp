#include "common/ui/restart_dialog.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cwchar>

#include "imgui_internal.h"  // ImGui::BringWindowToDisplayFront
#include "common/util/log.h"

namespace fmvr::restart {
namespace {

constexpr const char* kPopupId = "Restart required###restart-dialog";

const char* g_setting = nullptr;
bool g_requested = false;
bool g_open = false;
bool g_haveWindow = false;
ImVec2 g_windowMin;
ImVec2 g_windowMax;

// A borderless, input-less window over the menu, kept just under the dialog.
// ImGui's own modal dimming covers the whole display, which in the headset
// would show as a dark slab around the menu panel.
void DrawDim() {
    if (!g_haveWindow) return;
    ImGui::SetNextWindowPos(g_windowMin, ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(g_windowMax.x - g_windowMin.x, g_windowMax.y - g_windowMin.y),
                             ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::Begin("##restart-dim", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoMove);
    ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
    ImGui::GetWindowDrawList()->AddRectFilled(g_windowMin, g_windowMax, IM_COL32(0, 0, 0, 150),
                                              ImGui::GetStyle().WindowRounding);
    ImGui::End();
    ImGui::PopStyleVar(2);
}

}  // namespace

void Prompt(const char* setting) {
    g_setting = setting;
    g_requested = true;
}

bool IsOpen() { return g_open || g_requested; }

void DimCurrentWindow() {
    g_windowMin = ImGui::GetWindowPos();
    g_windowMax = ImVec2(g_windowMin.x + ImGui::GetWindowWidth(),
                         g_windowMin.y + ImGui::GetWindowHeight());
    g_haveWindow = true;
}

Choice Draw(const ImVec2& centre) {
    if (g_requested) {
        ImGui::OpenPopup(kPopupId);
        g_requested = false;
    }
    Choice choice = Choice::None;
    // The built-in dimming is replaced by DrawDim().
    ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    if (ImGui::IsPopupOpen(kPopupId)) {
        DrawDim();
    }
    ImGui::SetNextWindowPos(centre, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal(kPopupId, nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove |
                                   ImGuiWindowFlags_NoSavedSettings)) {
        g_open = true;
        ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
        const ImGuiStyle& style = ImGui::GetStyle();
        const float width = ImGui::GetFontSize() * 20.0f;
        const auto centredText = [&](const char* text) {
            ImGui::SetCursorPosX(style.WindowPadding.x +
                                 std::max(0.0f, (width - ImGui::CalcTextSize(text).x) * 0.5f));
            ImGui::TextUnformatted(text);
        };
        ImGui::Dummy(ImVec2(width, 0.0f));
        char line[160]{};
        std::snprintf(line, sizeof(line), "%s changes when the game restarts.",
                      g_setting != nullptr ? g_setting : "This setting");
        centredText(line);
        centredText("Restart the game now?");
        ImGui::Dummy(ImVec2(width, style.ItemSpacing.y));

        const float buttonWidth = ImGui::CalcTextSize("Restart").x + style.FramePadding.x * 6.0f;
        const float total = buttonWidth * 2.0f + style.ItemSpacing.x;
        ImGui::SetCursorPosX(style.WindowPadding.x + std::max(0.0f, (width - total) * 0.5f));
        if (ImGui::Button("Restart", ImVec2(buttonWidth, 0.0f))) {
            choice = Choice::Restart;
        }
        ImGui::SetItemDefaultFocus();
        ImGui::SameLine();
        if (ImGui::Button("Not yet", ImVec2(buttonWidth, 0.0f)) ||
            ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
            ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)) {
            choice = Choice::NotYet;
        }
        if (choice != Choice::None) {
            ImGui::CloseCurrentPopup();
            g_open = false;
        }
        ImGui::EndPopup();
    } else {
        g_open = false;
    }
    ImGui::PopStyleColor();
    g_haveWindow = false;
    return choice;
}

bool RestartGame(unsigned steamAppId, const wchar_t* packageApp) {
    wchar_t system[MAX_PATH]{};
    if (::GetSystemDirectoryW(system, MAX_PATH) == 0) return false;
    // The helper waits for this process to go so the launcher no longer sees
    // the game running, then asks it (Steam, or the shell for a package) to
    // start it again.
    wchar_t target[256]{};
    if (packageApp) {
        std::swprintf(target, 256, L"shell:AppsFolder\\%ls", packageApp);
    } else {
        std::swprintf(target, 256, L"steam://rungameid/%u", steamAppId);
    }
    wchar_t command[1024]{};
    std::swprintf(command, 1024,
                  L"\"%ls\\WindowsPowerShell\\v1.0\\powershell.exe\" -NoProfile -NonInteractive "
                  L"-WindowStyle Hidden -Command \"Wait-Process -Id %lu -ErrorAction "
                  L"SilentlyContinue; Start-Sleep -Seconds 3; Start-Process '%ls'\"",
                  system, ::GetCurrentProcessId(), target);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION process{};
    // Leave the game's job object when allowed, so the helper outlives the game.
    BOOL started = ::CreateProcessW(nullptr, command, nullptr, nullptr, FALSE,
                                    CREATE_NO_WINDOW | CREATE_BREAKAWAY_FROM_JOB, nullptr,
                                    nullptr, &startup, &process);
    if (!started) {
        started = ::CreateProcessW(nullptr, command, nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                                   nullptr, nullptr, &startup, &process);
    }
    if (!started) {
        GVR_ERROR("restart: could not start the relaunch helper (error %lu)", ::GetLastError());
        return false;
    }
    ::CloseHandle(process.hThread);
    ::CloseHandle(process.hProcess);
    GVR_INFO("restart: exiting; %ls starts again shortly", target);
    ::TerminateProcess(::GetCurrentProcess(), 0);
    return true;
}

}  // namespace fmvr::restart
