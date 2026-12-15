#include "ui/overlay12.h"

#include "hooks/window_spoof.h"
#include "ui/center_gesture.h"
#include "ui/desktop_window_size.h"
#include "ui/menu_toggle_gesture.h"

#include <windows.h>

#include <d3d12.h>
#include <dxgi1_4.h>
#include <xinput.h>

#include <cmath>
#include <algorithm>
#include <cstdio>
#include <cwchar>
#include <atomic>
#include <string>
#include <vector>

#include "imgui.h"
#include "imgui_impl_dx12.h"
#include "imgui_impl_win32.h"
#include "imgui_internal.h"  // ImGui::FocusItem

#include "hooks/dx12_hud_survey.h"
#include "hooks/dx12_shader_hunter.h"
#include "common/input_block.h"
#include "integrations/upscaler_guides.h"
#include "openxr/xr_head_tracker.h"
#include "openxr/afw_plugin.h"
#include "common/ui/restart_dialog.h"
#include "common/util/log.h"
#include "vr12_game.h"
#include "vr12_game_config.h"
#include "vr12_settings.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam,
                                                             LPARAM lParam);

namespace fmvr::ui12 {
namespace {

constexpr UINT kSrvCount = 64;

enum class State { Uninitialised, Ready, Failed };
State g_state = State::Uninitialised;
bool g_visible = false;
bool g_drawnThisFrame = false;

ID3D12Device* g_device = nullptr;
ID3D12DescriptorHeap* g_srvHeap = nullptr;
ID3D12DescriptorHeap* g_rtvHeap = nullptr;
ID3D12CommandAllocator* g_allocator = nullptr;
ID3D12GraphicsCommandList* g_list = nullptr;
ID3D12Fence* g_fence = nullptr;
HANDLE g_fenceEvent = nullptr;
UINT64 g_fenceValue = 0;
DXGI_FORMAT g_format = DXGI_FORMAT_UNKNOWN;

HWND g_window = nullptr;
WNDPROC g_originalWndProc = nullptr;

// ImGui's DX12 backend asks the application for SRV descriptors; hand them
// out of one small heap.
UINT g_srvIncrement = 0;
std::vector<UINT> g_freeSrvSlots;

void AllocSrv(ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE* cpu,
              D3D12_GPU_DESCRIPTOR_HANDLE* gpu) {
    const UINT slot = g_freeSrvSlots.empty() ? 0 : g_freeSrvSlots.back();
    if (!g_freeSrvSlots.empty()) {
        g_freeSrvSlots.pop_back();
    }
    cpu->ptr = g_srvHeap->GetCPUDescriptorHandleForHeapStart().ptr + slot * g_srvIncrement;
    gpu->ptr = g_srvHeap->GetGPUDescriptorHandleForHeapStart().ptr + slot * g_srvIncrement;
}

void FreeSrv(ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE cpu, D3D12_GPU_DESCRIPTOR_HANDLE) {
    g_freeSrvSlots.push_back(static_cast<UINT>(
        (cpu.ptr - g_srvHeap->GetCPUDescriptorHandleForHeapStart().ptr) / g_srvIncrement));
}

// The backbuffer can be larger than the window showing it (a square render
// resolution taller than the monitor, say). ImGui lays out in backbuffer
// pixels, so mouse positions, which arrive in window pixels, are rescaled.
UINT g_backbufferWidth = 0;
UINT g_backbufferHeight = 0;

bool g_guideOpen = false;  // the Set centre prompt is showing
bool g_blockingInput = false;  // the game is not being given input right now
bool g_runUnfocused = false;
bool g_allowLargeWindow = false;  // set by SizeWindowForRender
// The client size SizeWindowForRender wants. The game resizes its window on
// its own schedule (to its monitor's size); each time, the render size is put
// back afterwards (kReapplySize), so the game sees a real resize and resizes
// its swapchain to follow. Bending its resize to the same size instead does
// not work: without a size change the game never resizes its swapchain.
int g_targetClientWidth = 0;
int g_targetClientHeight = 0;
constexpr UINT kReapplySize = WM_APP + 0x46;
std::atomic<unsigned> g_reapplied{0};
constexpr unsigned kMaxReapplies = 30;
std::atomic<unsigned> g_sizeMessagesLogged{0};

// The window size, frame included, for the target client size.
bool TargetWindowSize(HWND window, int* width, int* height) {
    if (g_targetClientWidth <= 0 || g_targetClientHeight <= 0) return false;
    const DWORD style = static_cast<DWORD>(::GetWindowLongPtrW(window, GWL_STYLE));
    const DWORD exStyle = static_cast<DWORD>(::GetWindowLongPtrW(window, GWL_EXSTYLE));
    RECT rect{0, 0, g_targetClientWidth, g_targetClientHeight};
    if (!::AdjustWindowRectEx(&rect, style, FALSE, exStyle)) return false;
    *width = rect.right - rect.left;
    *height = rect.bottom - rect.top;
    return true;
}

// Virtual window: the real window's size, frame included: window_size wide
// (fitted to the work area) at the render's aspect.
bool DesktopWindowExtent(HWND window, int* width, int* height) {
    int virtualWidth = 0;
    int virtualHeight = 0;
    if (!hooks12::VirtualClientSize(&virtualWidth, &virtualHeight)) return false;
    MONITORINFO monitor{sizeof(monitor)};
    if (!::GetMonitorInfoW(::MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor)) {
        return false;
    }
    const DWORD style = static_cast<DWORD>(::GetWindowLongPtrW(window, GWL_STYLE));
    const DWORD exStyle = static_cast<DWORD>(::GetWindowLongPtrW(window, GWL_EXSTYLE));
    RECT frame{0, 0, 0, 0};
    ::AdjustWindowRectEx(&frame, style, FALSE, exStyle);
    const int frameWidth = frame.right - frame.left;
    const int frameHeight = frame.bottom - frame.top;
    const DesktopWindowSize fit = FitDesktopWindow(
        static_cast<unsigned>(virtualWidth), static_cast<unsigned>(virtualHeight),
        vr12::GetSettings().windowSize.load(),
        (monitor.rcWork.right - monitor.rcWork.left) - frameWidth,
        (monitor.rcWork.bottom - monitor.rcWork.top) - frameHeight);
    if (fit.width <= 0) return false;
    *width = fit.width + frameWidth;
    *height = fit.height + frameHeight;
    return true;
}

void KeepDesktopWindowSize(HWND window) {
    int width = 0;
    int height = 0;
    RECT rect{};
    if (::IsIconic(window) || !DesktopWindowExtent(window, &width, &height) ||
        !::GetWindowRect(window, &rect)) {
        return;
    }
    if (rect.right - rect.left == width && rect.bottom - rect.top == height) return;
    if (::IsZoomed(window)) ::ShowWindow(window, SW_RESTORE);
    ::SetWindowPos(window, nullptr, 0, 0, width, height,
                   SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOMOVE);
    GVR_INFO("virtual window: desktop window %dx%d", width, height);
}

bool IsModHotkey(int vk);

// The executable name of the process that owns a thread, or "" if unknown.
std::wstring ThreadProcessName(DWORD thread) {
    std::wstring name;
    const HANDLE threadHandle = ::OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, thread);
    if (!threadHandle) return name;
    const DWORD process = ::GetProcessIdOfThread(threadHandle);
    ::CloseHandle(threadHandle);
    const HANDLE processHandle = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process);
    if (!processHandle) return name;
    wchar_t path[MAX_PATH]{};
    DWORD length = MAX_PATH;
    if (::QueryFullProcessImageNameW(processHandle, 0, path, &length)) {
        const wchar_t* slash = std::wcsrchr(path, L'\\');
        name = slash ? slash + 1 : path;
    }
    ::CloseHandle(processHandle);
    return name;
}

// Windows sends controller input (Windows.Gaming.Input) only to the
// foreground window, and with run_unfocused the game keeps rendering, so a
// lost focus shows in the headset only as dead controls. Log each change and
// the program that took the foreground (bounded).
void LogFocusChange(UINT message, WPARAM wParam, LPARAM lParam) {
    if (message != WM_ACTIVATEAPP) return;
    static int budget = 200;
    if (budget <= 0) return;
    --budget;
    if (wParam) {
        GVR_INFO("focus: the game window is in front again");
        return;
    }
    const std::wstring taker = ThreadProcessName(static_cast<DWORD>(lParam));
    GVR_WARN("focus: the game window lost the foreground to %ls; the controller gets no input "
             "until the game window is clicked or Alt+Tabbed back",
             taker.empty() ? L"(unknown program)" : taker.c_str());
}

LRESULT CALLBACK WndProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    LogFocusChange(message, wParam, lParam);
    if (g_visible || g_guideOpen) {
        LPARAM forImGui = lParam;
        RECT client{};
        if (message == WM_MOUSEMOVE && g_backbufferWidth != 0 && ::GetClientRect(window, &client) &&
            client.right > 0 && client.bottom > 0) {
            const int x = static_cast<short>(LOWORD(lParam)) * static_cast<int>(g_backbufferWidth) /
                          client.right;
            const int y = static_cast<short>(HIWORD(lParam)) * static_cast<int>(g_backbufferHeight) /
                          client.bottom;
            forImGui = MAKELPARAM(x, y);
        }
        ImGui_ImplWin32_WndProcHandler(window, message, wParam, forImGui);
    }

    // Messages the game must not see are finished off by the system's default
    // handling instead of being passed on.
    bool hide = false;
    if (g_blockingInput) {
        // Keyboard and mouse, including the raw input the game registers for.
        hide |= message == WM_INPUT;
        hide |= message >= WM_KEYFIRST && message <= WM_KEYLAST;
        hide |= message >= WM_MOUSEFIRST && message <= WM_MOUSELAST;
    }
    if (g_runUnfocused) {
        // The game pauses, and minimises itself, when told it has lost the
        // foreground. In a headset the desktop focus is irrelevant.
        hide |= message == WM_ACTIVATEAPP && wParam == FALSE;
        hide |= message == WM_ACTIVATE && LOWORD(wParam) == WA_INACTIVE;
        hide |= message == WM_KILLFOCUS;
    }
    if (g_allowLargeWindow && message == WM_GETMINMAXINFO) {
        // Windows limits a window to the desktop's size; the square render
        // window is larger than the monitor.
        const LRESULT result =
            ::CallWindowProcW(g_originalWndProc, window, message, wParam, lParam);
        auto* info = reinterpret_cast<MINMAXINFO*>(lParam);
        info->ptMaxTrackSize = {16384, 16384};
        info->ptMaxSize = {16384, 16384};
        return result;
    }
    if (hooks12::WindowSpoofActive()) {
        int virtualWidth = 0;
        int virtualHeight = 0;
        const bool known = hooks12::VirtualClientSize(&virtualWidth, &virtualHeight);
        if (message == kReapplySize) {
            // The render size changed: the game is told its window was resized.
            KeepDesktopWindowSize(window);
            if (known && !::IsIconic(window)) {
                GVR_INFO("virtual window: the game is told its client is %dx%d", virtualWidth,
                         virtualHeight);
                ::CallWindowProcW(g_originalWndProc, window, WM_SIZE, SIZE_RESTORED,
                                  MAKELPARAM(virtualWidth, virtualHeight));
            }
            return 0;
        }
        if (known && message == WM_WINDOWPOSCHANGING) {
            auto* pos = reinterpret_cast<WINDOWPOS*>(lParam);
            int width = 0;
            int height = 0;
            if (!(pos->flags & SWP_NOSIZE) && DesktopWindowExtent(window, &width, &height) &&
                (pos->cx != width || pos->cy != height)) {
                if (fmvr::log::CountCall(g_sizeMessagesLogged) < 40) {
                    GVR_INFO("virtual window: the game sizes its window %dx%d; kept at %dx%d",
                             pos->cx, pos->cy, width, height);
                }
                pos->cx = width;
                pos->cy = height;
                if (!(pos->flags & SWP_NOMOVE)) {
                    // The game centres its window for the size it believes
                    // in, which puts the real one off the screen.
                    MONITORINFO monitor{sizeof(monitor)};
                    if (::GetMonitorInfoW(::MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST),
                                          &monitor)) {
                        const RECT& work = monitor.rcWork;
                        pos->x = std::clamp(pos->x, static_cast<int>(work.left),
                                            std::max(static_cast<int>(work.left),
                                                     static_cast<int>(work.right) - width));
                        pos->y = std::clamp(pos->y, static_cast<int>(work.top),
                                            std::max(static_cast<int>(work.top),
                                                     static_cast<int>(work.bottom) - height));
                    }
                }
            }
        }
        if (known && message == WM_SIZE && wParam != SIZE_MINIMIZED) {
            lParam = MAKELPARAM(virtualWidth, virtualHeight);
        }
        RECT client{};
        if (known && message >= WM_MOUSEFIRST && message <= WM_MOUSELAST &&
            message != WM_MOUSEWHEEL && message != WM_MOUSEHWHEEL &&
            ::GetClientRect(window, &client) && client.right > 0 && client.bottom > 0) {
            // Mouse positions in the virtual client area.
            const int x = static_cast<short>(LOWORD(lParam)) * virtualWidth / client.right;
            const int y = static_cast<short>(HIWORD(lParam)) * virtualHeight / client.bottom;
            lParam = MAKELPARAM(x, y);
        }
    }
    if (message == kReapplySize) {
        int width = 0;
        int height = 0;
        RECT client{};
        if (!::IsIconic(window) && ::GetClientRect(window, &client) &&
            (client.right != g_targetClientWidth || client.bottom != g_targetClientHeight) &&
            TargetWindowSize(window, &width, &height)) {
            if (::IsZoomed(window)) ::ShowWindow(window, SW_RESTORE);
            ::SetWindowPos(window, nullptr, 0, 0, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
            ::GetClientRect(window, &client);
            GVR_INFO("overlay: render size put back after the game's resize (%u): client %ldx%ld",
                     g_reapplied.load(), client.right, client.bottom);
        }
        return 0;
    }
    if (g_allowLargeWindow && message == WM_SIZE && wParam != SIZE_MINIMIZED) {
        const int width = LOWORD(lParam);
        const int height = HIWORD(lParam);
        if (fmvr::log::CountCall(g_sizeMessagesLogged) < 40) {
            GVR_INFO("overlay: WM_SIZE %d x %d (type %llu)", width, height,
                     static_cast<unsigned long long>(wParam));
        }
        if ((width != g_targetClientWidth || height != g_targetClientHeight) &&
            g_targetClientWidth > 0 && fmvr::log::CountCall(g_reapplied) < kMaxReapplies) {
            ::PostMessageW(window, kReapplySize, 0, 0);
        }
    }
    // F10 is a system key: the default handling of its WM_SYSKEYUP enters the
    // window-menu loop, which holds the game's window thread (and with it the
    // game's frames) until another key ends it. The mod's own hotkeys never
    // reach the game or the default handling, except Alt+F4 (F4 is the menu
    // key), which Windows turns into closing the game.
    const bool systemKey = message == WM_SYSKEYDOWN || message == WM_SYSKEYUP ||
                           message == WM_SYSCHAR;
    const bool altF4 = wParam == VK_F4 && (lParam & (1 << 29)) != 0;
    if (systemKey && !altF4 && (wParam == VK_F10 || IsModHotkey(static_cast<int>(wParam)))) {
        return 0;
    }
    if (hide) {
        if (systemKey && (wParam == VK_MENU || wParam == VK_F10)) return 0;
        return ::DefWindowProcW(window, message, wParam, lParam);
    }
    return ::CallWindowProcW(g_originalWndProc, window, message, wParam, lParam);
}

// The render's width for a height of `side`: wide enough that the game's
// horizontal field of view covers the headset's, given that the game renders
// at most ~90.7 degrees vertically (docs/ENGINE-NOTES.md, "Field of view").
// Square until the headset's field of view is known.
int RenderWidthFor(int side, const xr12::Stats& stats) {
    if (stats.fovHorizontalDegrees <= 0.0f || stats.fovVerticalDegrees <= 0.0f) return side;
    constexpr float kHalfRad = 0.5f / 57.29578f;
    const float tanH = std::tan(stats.fovHorizontalDegrees * kHalfRad);
    const float tanV = std::min(std::tan(stats.fovVerticalDegrees * kHalfRad),
                                std::tan(90.7f * kHalfRad));
    const float aspect = std::clamp(tanH / tanV, 1.0f, 2.0f);
    return (static_cast<int>(static_cast<float>(side) * aspect) + 7) & ~7;
}

// In windowed mode Forza Motorsport renders at the window's client size
// ("Native window resolution"; its settings file's resolution is ignored).
// For a square render the window is made render_size x render_size, larger
// than the monitor; WM_GETMINMAXINFO is answered so Windows allows that. The
// game sees the resize and resizes its swapchain. Attempts are bounded so a
// game that refuses does not get resized every second.

void SizeWindowForRender(const DXGI_SWAP_CHAIN_DESC& desc) {
    static int attempts = 0;
    const int side = vr12::GetSettings().renderSize.load();
    if (side <= 0 || !desc.Windowed || attempts >= 4 || ::IsIconic(g_window)) {
        return;
    }
    const xr12::Stats stats = xr12::GetStats();
    if (stats.fovHorizontalDegrees <= 0.0f) return;  // the headset's FOV is not known yet
    {
        // Remembered for the next start (WantedRenderSize).
        vr12::Settings& settings = vr12::GetSettings();
        if (std::fabs(settings.headsetFovH.load() - stats.fovHorizontalDegrees) > 0.05f ||
            std::fabs(settings.headsetFovV.load() - stats.fovVerticalDegrees) > 0.05f) {
            settings.headsetFovH.store(stats.fovHorizontalDegrees);
            settings.headsetFovV.store(stats.fovVerticalDegrees);
            vr12::SaveSettings();
            GVR_INFO("overlay: headset field of view %.1f x %.1f remembered",
                     stats.fovHorizontalDegrees, stats.fovVerticalDegrees);
        }
    }
    const int width = RenderWidthFor(side, stats);
    static int lastTarget = 0;
    if (lastTarget != width * 65536 + side) {  // a new size gets its own attempts
        lastTarget = width * 65536 + side;
        attempts = 0;
    }
    if (hooks12::WindowSpoofActive()) {
        // The game's size is fixed for the session (window_spoof.cpp); a
        // changed render size applies at the next start.
        g_targetClientWidth = width;
        g_targetClientHeight = side;
        int sessionWidth = 0;
        int sessionHeight = 0;
        if (!hooks12::VirtualClientSize(&sessionWidth, &sessionHeight) ||
            (desc.BufferDesc.Width == static_cast<UINT>(sessionWidth) &&
             desc.BufferDesc.Height == static_cast<UINT>(sessionHeight))) {
            return;
        }
        ++attempts;
        GVR_INFO("virtual window: render %dx%d, swapchain %ux%u (attempt %d)", sessionWidth,
                 sessionHeight, desc.BufferDesc.Width, desc.BufferDesc.Height, attempts);
        ::PostMessageW(g_window, kReapplySize, 0, 0);
        return;
    }
    RECT client{};
    if (!::GetClientRect(g_window, &client)) return;
    if (client.right == width && client.bottom == side) {
        return;  // the window is right; the swapchain follows when the game resizes
    }
    ++attempts;
    {
        RECT before{};
        ::GetWindowRect(g_window, &before);
        GVR_INFO("overlay: game window at (%ld,%ld) %ldx%ld, client %ldx%ld, style 0x%08lX%s; "
                 "render size put back %u times so far",
                 before.left, before.top, before.right - before.left, before.bottom - before.top,
                 client.right, client.bottom,
                 static_cast<unsigned long>(::GetWindowLongPtrW(g_window, GWL_STYLE)),
                 ::IsZoomed(g_window) ? ", maximised" : "", g_reapplied.load());
    }
    g_targetClientWidth = width;
    g_targetClientHeight = side;
    int windowWidth = 0;
    int windowHeight = 0;
    if (!TargetWindowSize(g_window, &windowWidth, &windowHeight)) {
        GVR_WARN("overlay: could not calculate the window size (error %lu)", ::GetLastError());
        return;
    }
    g_allowLargeWindow = true;
    if (::IsZoomed(g_window)) {
        // A maximised window snaps back to its monitor.
        ::ShowWindow(g_window, SW_RESTORE);
    }
    if (!::SetWindowPos(g_window, nullptr, 0, 0, windowWidth, windowHeight,
                        SWP_NOZORDER | SWP_NOACTIVATE)) {
        GVR_WARN("overlay: could not resize the window (error %lu)", ::GetLastError());
        return;
    }
    ::GetClientRect(g_window, &client);
    GVR_INFO("overlay: window client %ldx%ld for a %dx%d render (swapchain %ux%u, attempt %d)",
             client.right, client.bottom, width, side, desc.BufferDesc.Width,
             desc.BufferDesc.Height, attempts);
}

bool Initialise(IDXGISwapChain* swapChain, ID3D12CommandQueue* queue) {
    DXGI_SWAP_CHAIN_DESC desc{};
    if (FAILED(swapChain->GetDesc(&desc)) || FAILED(queue->GetDevice(IID_PPV_ARGS(&g_device)))) {
        return false;
    }
    g_window = desc.OutputWindow;
    g_format = desc.BufferDesc.Format;

    D3D12_DESCRIPTOR_HEAP_DESC srvDesc{};
    srvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    srvDesc.NumDescriptors = kSrvCount;
    srvDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    D3D12_DESCRIPTOR_HEAP_DESC rtvDesc{};
    rtvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtvDesc.NumDescriptors = 1;
    if (FAILED(g_device->CreateDescriptorHeap(&srvDesc, IID_PPV_ARGS(&g_srvHeap))) ||
        FAILED(g_device->CreateDescriptorHeap(&rtvDesc, IID_PPV_ARGS(&g_rtvHeap))) ||
        FAILED(g_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                IID_PPV_ARGS(&g_allocator))) ||
        FAILED(g_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_allocator, nullptr,
                                           IID_PPV_ARGS(&g_list))) ||
        FAILED(g_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_fence)))) {
        return false;
    }
    g_list->Close();
    g_fenceEvent = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_srvIncrement =
        g_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    for (UINT slot = kSrvCount; slot-- > 0;) {
        g_freeSrvSlots.push_back(slot);
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    ImGui::StyleColorsDark();

    if (!ImGui_ImplWin32_Init(g_window)) {
        return false;
    }
    ImGui_ImplDX12_InitInfo info;
    info.Device = g_device;
    info.CommandQueue = queue;
    info.NumFramesInFlight = 2;
    info.RTVFormat = g_format;
    info.SrvDescriptorHeap = g_srvHeap;
    info.SrvDescriptorAllocFn = &AllocSrv;
    info.SrvDescriptorFreeFn = &FreeSrv;
    if (!ImGui_ImplDX12_Init(&info)) {
        return false;
    }

    vr12::LoadSettings();
    g_runUnfocused = vr12::GetSettings().runUnfocused.load();
    g_originalWndProc = reinterpret_cast<WNDPROC>(
        ::SetWindowLongPtrW(g_window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&WndProc)));
    SizeWindowForRender(desc);
    if (vr12::GetSettings().inputHook.load()) {
        hooks12::InstallInputBlock();
    } else {
        GVR_WARN("input_hook = 0: XInputGetState not wrapped (bisection switch)");
    }
    GVR_INFO("overlay ready (menu key code %d)", vr12::GetSettings().keyMenu.load());
    return true;
}

// Sizes the overlay for the resolution. In the headset the backbuffer is
// spread over the whole field of view, so the overlay has to take the same
// share of the picture whatever the pixel count: a 1280x720 layout scaled to
// fit, times the user's own factor. Call between frames.
float g_appliedScale = 0.0f;

float ApplyScale(float width, float height) {
    const float fit = (width / 1280.0f < height / 720.0f) ? width / 1280.0f : height / 720.0f;
    const float scale = fit * vr12::GetSettings().menuScale.load();
    if (scale != g_appliedScale) {
        ImGuiStyle style;
        ImGui::StyleColorsDark(&style);
        style.ScaleAllSizes(scale);
        style.FontScaleMain = scale;
        ImGui::GetStyle() = style;
        g_appliedScale = scale;
    }
    return scale;
}

// --- Hotkeys ----------------------------------------------------------
// Six actions, each bound to one key the user can change (Hotkeys tab).

enum HotkeyId {
    kKeyMenu,
    kKeyRecentre,
    kKeySetCentre,
    kKeyResetCentre,
    kKeyToggleHud,
    kKeyPicture,
    kKeySeatUp,
    kKeySeatDown,
    kKeySeatRight,
    kKeySeatLeft,
    kKeySeatForward,
    kKeySeatBack,
    kHotkeyCount
};

// A hotkey is a virtual-key code in the low byte plus modifier bits.
constexpr int kCtrl = 0x100;
constexpr int kAlt = 0x200;
constexpr int kShift = 0x400;
constexpr int kModifiers = kCtrl | kAlt | kShift;

struct Hotkey {
    const char* action;
    std::atomic<int>* key;
    int defaultKey;
    bool down;
};

Hotkey* Hotkeys() {
    vr12::Settings& s = vr12::GetSettings();
    static Hotkey keys[kHotkeyCount] = {
        {"Open / close this menu", &s.keyMenu, VK_F4, false},
        {"Recenter", &s.keyRecentre, VK_F5, false},
        {"Home position", &s.keySetCentre, VK_F6, false},
        {"Reset center", &s.keyResetCentre, VK_F7, false},
        {"Show / hide the race HUD", &s.keyToggleHud, VK_F8, false},
        {"Save a picture of the 3D view", &s.keyPicture, VK_F9, false},
        {"Seat up", &s.keySeatUp, kCtrl | VK_UP, false},
        {"Seat down", &s.keySeatDown, kCtrl | VK_DOWN, false},
        {"Seat right", &s.keySeatRight, kCtrl | VK_RIGHT, false},
        {"Seat left", &s.keySeatLeft, kCtrl | VK_LEFT, false},
        {"Seat forward", &s.keySeatForward, kAlt | VK_UP, false},
        {"Seat back", &s.keySeatBack, kAlt | VK_DOWN, false},
    };
    return keys;
}

bool IsModHotkey(int vk) {
    if (vk == 0) return false;
    const Hotkey* keys = Hotkeys();
    for (int i = 0; i < kHotkeyCount; ++i) {
        if ((keys[i].key->load() & 0xFF) == vk) return true;
    }
    return false;
}

// Index of the hotkey waiting for a key press on the Hotkeys tab, or -1.
int g_rebinding = -1;

bool KeyIsDown(int vk) {
    return vk != 0 && (::GetAsyncKeyState(vk) & 0x8000) != 0;
}

int HeldModifiers() {
    return (KeyIsDown(VK_CONTROL) ? kCtrl : 0) | (KeyIsDown(VK_MENU) ? kAlt : 0) |
           (KeyIsDown(VK_SHIFT) ? kShift : 0);
}

bool GameWindowInFront() {
    DWORD process = 0;
    ::GetWindowThreadProcessId(::GetForegroundWindow(), &process);
    return process == ::GetCurrentProcessId();
}

// A hotkey with modifiers needs exactly those held, and the game's window in
// front (Ctrl / Alt + arrows are text-editing keys elsewhere); one without
// ignores the modifiers.
bool ComboDown(int combo) {
    if (!KeyIsDown(combo & 0xFF)) return false;
    const int modifiers = combo & kModifiers;
    // Alt+F4 closes the game; it does not also open the menu.
    if ((combo & 0xFF) == VK_F4 && modifiers == 0 && KeyIsDown(VK_MENU)) return false;
    return modifiers == 0 || (HeldModifiers() == modifiers && GameWindowInFront());
}

int EffectiveMenuKey() {
    return Hotkeys()[kKeyMenu].key->load();
}

// True once per press. Nothing fires while a key is being rebound.
bool HotkeyPressed(HotkeyId id) {
    Hotkey& hotkey = Hotkeys()[id];
    const int configured = hotkey.key->load();
    const bool down = ComboDown(id == kKeyMenu ? EffectiveMenuKey() : configured);
    const bool pressed = down && !hotkey.down && g_rebinding < 0;
    hotkey.down = down;
    return pressed;
}

// "Home", "Page Down", "F5"... as Windows names the key; "none" if unbound.
std::string KeyName(int combo) {
    if (combo == 0) {
        return "none";
    }
    std::string prefix;
    if (combo & kCtrl) prefix += "Ctrl+";
    if (combo & kAlt) prefix += "Alt+";
    if (combo & kShift) prefix += "Shift+";
    const int vk = combo & 0xFF;
    UINT scan = ::MapVirtualKeyW(static_cast<UINT>(vk), MAPVK_VK_TO_VSC);
    // The navigation cluster shares scan codes with the numeric keypad and
    // is told apart by the "extended" bit.
    switch (vk) {
        case VK_INSERT: case VK_DELETE: case VK_HOME: case VK_END: case VK_PRIOR: case VK_NEXT:
        case VK_LEFT: case VK_RIGHT: case VK_UP: case VK_DOWN: case VK_DIVIDE: case VK_NUMLOCK:
        case VK_RCONTROL: case VK_RMENU:
            scan |= 0x100;
            break;
        default:
            break;
    }
    char name[64] = {};
    if (scan != 0 && ::GetKeyNameTextA(static_cast<LONG>(scan << 16), name, sizeof(name)) > 0) {
        return prefix + name;
    }
    std::snprintf(name, sizeof(name), "Key 0x%02X", vk);
    return prefix + name;
}

std::string HotkeyName(HotkeyId id) {
    const int key = Hotkeys()[id].key->load();
    return KeyName(id == kKeyMenu ? EffectiveMenuKey() : key);
}

// A button label carrying its shortcut, e.g. "Recentre (Home)". The part
// after ### keeps the widget's identity when the key changes.
std::string Labelled(const char* text, HotkeyId id, const char* widgetId) {
    const int vk = Hotkeys()[id].key->load();
    std::string label = text;
    if (vk != 0) {
        label += " (" + KeyName(vk) + ")";
    }
    return label + "###" + widgetId;
}

// The menu's Set center button starts a two-step guided action:
//   1. first press of Set centre: a prompt asks the user to put their head
//      where they want it and press again;
//   2. second press: the head's position becomes the driving position, and a
//      prompt asks them to sit back and press Recentre;
//   3. Recentre finishes it.
// On a controller it is one hold of the left thumbstick instead (see
// PollLeftStick): the hold sets the position and HoldSitBack asks the user to
// sit back before letting go, which recentres.
enum class CentreGuide { Idle, PlaceHead, SitBack, HoldSitBack };
CentreGuide g_centreGuide = CentreGuide::Idle;
int g_centerHoldSource = -1;  // 0 keyboard, 1-4 controller; -1 no held prompt.
bool g_centerError = false;
bool g_guideCaptured = false;

bool CaptureCenter() {
    g_centerError = !xr12::SetSeatFromHead();
    if (!g_centerError) {
        g_centerError = !vr12::SaveSettings();
    }
    return !g_centerError;
}

void OnSetCentrePressed() {
    if (g_centreGuide == CentreGuide::PlaceHead) {
        if (!g_guideCaptured) {
            g_guideCaptured = xr12::SetSeatFromHead();
        }
        g_centerError = !g_guideCaptured || !vr12::SaveSettings();
        if (!g_centerError) {
            g_centreGuide = CentreGuide::SitBack;
        }
    } else {
        g_centerError = false;
        g_guideCaptured = false;
        g_centreGuide = CentreGuide::PlaceHead;
    }
}

void OnRecentrePressed() {
    xr12::RecenterHead();
    g_centreGuide = CentreGuide::Idle;
    g_centerHoldSource = -1;
}

void OnResetCentrePressed() {
    vr12::Settings& settings = vr12::GetSettings();
    settings.seatX.store(0.0f);
    settings.seatY.store(0.0f);
    settings.seatZ.store(0.0f);
    vr12::SaveSettings();
    g_centreGuide = CentreGuide::Idle;
    g_centerHoldSource = -1;
}

// Hides the race HUD, or puts it back the way it was shown before. The pause
// menu and other full-screen game UI are shown whatever the HUD mode.
void OnToggleHudPressed() {
    vr12::Settings& settings = vr12::GetSettings();
    const int mode = settings.hudMode.load();
    if (mode == 2) {
        settings.hudMode.store(settings.hudShownMode.load());
    } else {
        settings.hudShownMode.store(mode);
        settings.hudMode.store(2);
    }
    vr12::SaveSettings();
}

void DrawCentreGuide(const ImVec2& display) {
    // A little above the middle of the view (a quarter of the way to the top):
    // in the line of sight, but not on top of where the user is looking.
    ImGui::SetNextWindowPos(ImVec2(display.x * 0.5f, display.y * 0.5f), ImGuiCond_Always,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowBgAlpha(0.9f);
    // The thumbstick-hold step is only a message: the user is holding a stick,
    // not navigating, so it takes no focus or input.
    const bool holdStep = g_centreGuide == CentreGuide::HoldSitBack;
    if (!holdStep) {
        ImGui::SetNextWindowFocus();  // it is the only window while it is up
    }
    // Twice the menu's size, title and buttons included, so it cannot be
    // missed that a guided step is waiting.
    const float kGuideScale = 2.0f;
    const ImGuiStyle& style = ImGui::GetStyle();
    ImGui::PushFont(nullptr, style.FontSizeBase * kGuideScale);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(style.FramePadding.x * kGuideScale,
                                                           style.FramePadding.y * kGuideScale));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(style.WindowPadding.x * kGuideScale,
                                                            style.WindowPadding.y * kGuideScale));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(style.ItemSpacing.x * kGuideScale,
                                                          style.ItemSpacing.y * kGuideScale));
    ImGui::Begin("Set center", nullptr,
                 ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoMove |
                     (holdStep ? ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                                     ImGuiWindowFlags_NoFocusOnAppearing
                               : 0));
    if (holdStep) {
        ImGui::TextUnformatted("Home position is set.");
        ImGui::TextUnformatted("Now sit back comfortably and release the button.");
        ImGui::End();
        ImGui::PopStyleVar(3);
        ImGui::PopFont();
        return;
    }
    // Each step's own button takes the focus as the step comes up, so a pad
    // or the keyboard can confirm it straight away. The two buttons are
    // different widgets, so without this the focus is lost at the second step.
    // FocusItem, not SetKeyboardFocusHere: the latter also activates the
    // item, which for a button means pressing it.
    static CentreGuide focusedStep = CentreGuide::Idle;
    const bool focusStep = focusedStep != g_centreGuide || ImGui::IsWindowAppearing();
    focusedStep = g_centreGuide;
    const auto focusButton = [focusStep] {
        if (focusStep) {
            ImGui::FocusItem();
            ImGui::SetNavCursorVisible(true);
        }
    };
    if (g_centreGuide == CentreGuide::PlaceHead) {
        ImGui::TextUnformatted("Place your head where you would like it to be,");
        ImGui::TextUnformatted("then press Set center again.");
        const bool pressed = ImGui::Button("Set center###guideset");
        focusButton();
        if (pressed) {
            OnSetCentrePressed();
        }
    } else {
        ImGui::TextUnformatted("Now sit back comfortably and press Recenter.");
        const bool pressed =
            ImGui::Button(Labelled("Recenter", kKeyRecentre, "guiderecentre").c_str());
        focusButton();
        if (pressed) {
            OnRecentrePressed();
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel")) {
        g_centreGuide = CentreGuide::Idle;
    }
    if (g_centerError) {
        ImGui::TextWrapped("Could not capture or save home position. Check tracking and forzavr.log.");
    }
    ImGui::End();
    ImGui::PopStyleVar(3);
    ImGui::PopFont();
}

bool TogglePressed() {
    static MenuToggleGesture gesture;
    bool pressed = HotkeyPressed(kKeyMenu);

    bool sticks = false;
    const DWORD slots = vr12::GetSettings().padOpensMenu.load() ? XUSER_MAX_COUNT : 0;
    for (DWORD slot = 0; slot < slots; ++slot) {
        XINPUT_STATE state{};
        if (::XInputGetState(slot, &state) == ERROR_SUCCESS) {
            const WORD both = XINPUT_GAMEPAD_LEFT_THUMB | XINPUT_GAMEPAD_RIGHT_THUMB;
            sticks |= (state.Gamepad.wButtons & both) == both;
        }
    }
    pressed |= gesture.Update(sticks, false);
    return pressed;
}

// The left thumbstick centres the view. Pressed and let go, it recentres. Held
// in for one second, the head's position becomes the driving position there
// and then, a prompt asks the user to sit back, and letting go recentres. The
// right thumbstick going in during the press makes it the menu toggle instead
// (or whatever else): that press then does nothing here.
void PollLeftStick(bool allow = true) {
    static CenterGesture gestures[XUSER_MAX_COUNT];
    for (DWORD slot = 0; slot < XUSER_MAX_COUNT; ++slot) {
        XINPUT_STATE state{};
        const bool connected = ::XInputGetState(slot, &state) == ERROR_SUCCESS;
        const int source = static_cast<int>(slot) + 1;
        const bool left = (state.Gamepad.wButtons & XINPUT_GAMEPAD_LEFT_THUMB) != 0;
        const bool right = (state.Gamepad.wButtons & XINPUT_GAMEPAD_RIGHT_THUMB) != 0;
        const bool enabled = allow && connected && vr12::GetSettings().padHoldCentres.load();
        if (g_centerHoldSource == source && (!enabled || (left && right))) {
            g_centerHoldSource = -1;
            g_centreGuide = CentreGuide::Idle;
        }
        const auto events = gestures[slot].Update(source, left, ::GetTickCount64(),
            enabled && (g_centerHoldSource < 0 || g_centerHoldSource == source), left && right);
        if (events.capture && CaptureCenter()) {
            g_centerHoldSource = source;
            g_centreGuide = CentreGuide::HoldSitBack;
        } else if (events.capture) {
            g_visible = true;
        }
        if (events.recenter) {
            OnRecentrePressed();
        }
    }
}

void PollCenterKey(bool allow = true) {
    static CenterGesture gesture;
    const int key = vr12::GetSettings().keyRecentre.load();
    const bool down = ComboDown(key);
    const auto events = gesture.Update(key, down, ::GetTickCount64(),
        allow && key > 0 && g_rebinding < 0 && g_centerHoldSource <= 0);
    if (events.capture && CaptureCenter()) {
        g_centerHoldSource = 0;
        g_centreGuide = CentreGuide::HoldSitBack;
    } else if (events.capture) {
        g_visible = true;
    }
    if (events.recenter) OnRecentrePressed();
}

// The right thumbstick held in on its own for a second shows or hides the race
// HUD. Fires once per hold; the left thumbstick going in during the press
// makes it the menu toggle instead, and that press then does nothing here.
void PollRightStick(bool allow = true) {
    constexpr ULONGLONG kHoldMs = 1000;
    static bool wasDown = false;
    static bool spent = true;  // fired, cancelled, or in before this was switched on
    static ULONGLONG since = 0;

    if (!allow || !vr12::GetSettings().padHoldTogglesHud.load()) {
        wasDown = false;
        spent = true;
        return;
    }
    bool left = false;
    bool right = false;
    for (DWORD slot = 0; slot < XUSER_MAX_COUNT; ++slot) {
        XINPUT_STATE state{};
        if (::XInputGetState(slot, &state) == ERROR_SUCCESS) {
            left |= (state.Gamepad.wButtons & XINPUT_GAMEPAD_LEFT_THUMB) != 0;
            right |= (state.Gamepad.wButtons & XINPUT_GAMEPAD_RIGHT_THUMB) != 0;
        }
    }
    const ULONGLONG now = ::GetTickCount64();
    if (!right) {
        spent = false;
    } else if (!wasDown && !spent) {
        since = now;
    }
    if (right && left) {
        spent = true;
    }
    if (right && !spent && now - since >= kHoldMs) {
        spent = true;
        OnToggleHudPressed();
    }
    wasDown = right;
}

// A small square button showing a "reload" arrow (three quarters of a circle
// with an arrowhead), drawn by hand: the built-in font has no such glyph.
bool ReloadButton(const char* id, float side) {
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::Button(id, ImVec2(side, side));
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImU32 colour = ImGui::GetColorU32(ImGuiCol_Text);
    const ImVec2 centre(origin.x + side * 0.5f, origin.y + side * 0.5f);
    const float radius = side * 0.27f;
    const float thickness = side * 0.09f < 1.0f ? 1.0f : side * 0.09f;
    // Clockwise from the top-right gap round to the top (screen y points down).
    const float start = -0.35f;
    const float end = start + 4.6f;
    draw->PathArcTo(centre, radius, start, end, 24);
    draw->PathStroke(colour, 0, thickness);
    // Arrowhead at the start of the arc, pointing back along it.
    const ImVec2 tip(centre.x + radius * std::cos(start), centre.y + radius * std::sin(start));
    const float head = side * 0.2f;
    draw->AddTriangleFilled(ImVec2(tip.x + head * 0.75f, tip.y + head * 0.1f),
                            ImVec2(tip.x - head * 0.65f, tip.y + head * 0.2f),
                            ImVec2(tip.x + head * 0.2f, tip.y - head * 0.95f), colour);
    return pressed;
}

// A slider with a text box beside it for exact values. When the value is not
// the default, a small reload button between the two puts it back.
void SliderWithInput(const char* label, std::atomic<float>& value, float defaultValue,
                     float minimum, float maximum, const char* format) {
    float v = value.load();
    ImGui::PushID(label);
    ImGui::Dummy(ImVec2(0.0f, ImGui::GetStyle().ItemSpacing.y * 0.6f));  // air above the label
    ImGui::TextUnformatted(label);

    const float side = ImGui::GetFrameHeight();
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    // The reset button's space is reserved whether or not it is shown, so the
    // text boxes stay in one column. The text box only has to hold a few digits.
    const float sliderWidth = ImGui::GetContentRegionAvail().x * 0.86f - side - spacing;
    ImGui::SetNextItemWidth(sliderWidth);
    bool changed = ImGui::SliderFloat("##slider", &v, minimum, maximum, format);
    // The mouse wheel over either control nudges the value: 1% of the range
    // per notch, 0.1% with Ctrl held. Taking ownership of the wheel keeps it
    // from scrolling the window instead.
    const auto wheel = [&] {
        if (ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY) && ImGui::IsItemHovered()) {
            const ImGuiIO& io = ImGui::GetIO();
            if (io.MouseWheel != 0.0f) {
                v += io.MouseWheel * (maximum - minimum) * (io.KeyCtrl ? 0.001f : 0.01f);
                changed = true;
            }
        }
    };
    wheel();

    ImGui::SameLine();
    const float difference = v > defaultValue ? v - defaultValue : defaultValue - v;
    if (difference > (maximum - minimum) * 0.0005f) {
        if (ReloadButton("##reset", side)) {
            v = defaultValue;
            changed = true;
        }
        if (ImGui::IsItemHovered() || ImGui::IsItemFocused()) {
            char text[64];
            char number[24];
            std::snprintf(number, sizeof(number), format, defaultValue);
            std::snprintf(text, sizeof(text), "Reset to default (%s)", number);
            ImGui::SetTooltip("%s", text);
        }
    } else {
        ImGui::Dummy(ImVec2(side, side));
    }

    ImGui::SameLine();
    ImGui::SetNextItemWidth(-1.0f);
    changed |= ImGui::InputFloat("##input", &v, 0.0f, 0.0f, format);
    wheel();
    ImGui::PopID();
    if (changed) {
        value.store(v < minimum ? minimum : (v > maximum ? maximum : v));
    }
}

void DrawStats(const xr12::Stats& stats, const ImVec2& display) {
    // Near the middle: the corners of the picture are the hardest place to
    // read in a headset.
    ImGui::SetNextWindowPos(ImVec2(display.x * 0.5f, display.y * 0.68f), ImGuiCond_Always,
                            ImVec2(0.5f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.55f);
    ImGui::Begin("##stats", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    const float fps = stats.frameMs > 0.0f ? 1000.0f / stats.frameMs : 0.0f;
    const bool alternate = stats.sessionRunning && stats.immersive && !stats.mono;
    // Alternate eye: each eye gets every other frame.
    const float eyeFps = alternate ? fps * 0.5f : fps;
    ImGui::Text("%.1f fps (%.1f ms)   per eye: %.1f fps (%.1f ms)", fps, stats.frameMs, eyeFps,
                eyeFps > 0.0f ? 1000.0f / eyeFps : 0.0f);
    ImGui::Text("worst of last 120: %.1f ms", stats.worstFrameMs);
    guides::Resolution upscale;
    if (guides::CurrentResolution(&upscale)) {
        ImGui::Text("real %u x %u   upscaled %u x %u (DLSS)", upscale.inputWidth,
                    upscale.inputHeight, upscale.outputWidth, upscale.outputHeight);
    } else {
        ImGui::Text("real %u x %u (no upscaling)", stats.width, stats.height);
    }
    if (stats.sessionRunning) {
        ImGui::Text("%s", !stats.immersive ? "screen" : stats.mono ? "mono" : "alternate eye");
        ImGui::Text("game+GPU %.1f ms   headset wait %.1f ms   copy+submit %.1f ms", stats.gameMs,
                    stats.waitMs, stats.submitMs);
        if (stats.ofxrPairing) {
            ImGui::Text("OFXR pairs: %.1f fps (%llu submitted, %llu resets)",
                        stats.pairMs > 0 ? 1000.0f / stats.pairMs : 0.0f,
                        static_cast<unsigned long long>(stats.ofxrPairs),
                        static_cast<unsigned long long>(stats.ofxrResets));
            ImGui::Text("Provider: %s (generated fps not measured)",
                        stats.ofxrReady ? "ready" : stats.ofxrPending ? "pending" : "bypassed/priming");
        }
    } else {
        ImGui::TextUnformatted("headset not active");
    }
    ImGui::End();
}

// Hide something the game draws (a reflection, a visor...) by finding its
// shader with yes/no questions.
void DrawShaderHunt() {
    using namespace hooks12;
    const ShaderHuntStatus status = GetShaderHuntStatus();
    ImGui::Text("Hide an object or effect (%d hidden)", status.hiddenCount);
    if (status.capturing) {
        ImGui::TextUnformatted("Looking at what is being drawn...");
    } else if (!status.hunting) {
        if (ImGui::Button("Find something to hide")) {
            ShaderHuntStart();
        }
        if (ImGui::IsItemHovered() || ImGui::IsItemFocused()) {
            ImGui::SetTooltip("Look at the thing you want gone, then press this.\n"
                              "Parts of the picture will vanish; each time, answer\n"
                              "whether the thing you want gone has vanished too.\n"
                              "About eight answers find it.");
        }
        if (status.hiddenCount > 0) {
            ImGui::SameLine();
            if (ImGui::Button("Unhide everything")) {
                ShaderHuntUnhideAll();
            }
        }
    } else if (status.found) {
        ImGui::TextWrapped("Found it (%016llX). Only this is hidden now. Keep it hidden?",
                           static_cast<unsigned long long>(status.foundHash));
        if (ImGui::Button("Keep hidden")) {
            ShaderHuntKeepHidden();
        }
        ImGui::SameLine();
        if (ImGui::Button("No, cancel")) {
            ShaderHuntCancel();
        }
    } else {
        ImGui::Text("%d possibilities left. Is the thing you want gone still visible?",
                    status.remaining);
        if (ImGui::Button("It is gone")) {
            ShaderHuntAnswer(true);
        }
        ImGui::SameLine();
        if (ImGui::Button("Still there")) {
            ShaderHuntAnswer(false);
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) {
            ShaderHuntCancel();
        }
    }
}

void DrawSettingsTab(const xr12::Stats& stats);
void DrawUiTab();

// The Hotkeys tab: one row per action, click the key to change it.
void DrawHotkeysTab() {
    vr12::Settings& settings = vr12::GetSettings();
    Hotkey* hotkeys = Hotkeys();

    // Waiting for the new key: the first key to go down wins, Esc cancels.
    static bool wasDown[256] = {};
    if (g_rebinding >= 0) {
        for (int vk = 0x08; vk <= 0xFE; ++vk) {
            // Not the generic or side-specific modifier keys: they are held
            // for other things.
            if ((vk >= VK_SHIFT && vk <= VK_MENU) || (vk >= VK_LSHIFT && vk <= VK_RMENU) ||
                vk == VK_LWIN || vk == VK_RWIN) {
                continue;
            }
            const bool down = KeyIsDown(vk);
            const bool pressed = down && !wasDown[vk];
            wasDown[vk] = down;
            if (!pressed) {
                continue;
            }
            if (vk != VK_ESCAPE) {
                const int combo = vk | HeldModifiers();
                // One key, one action: take it away from any other.
                for (int i = 0; i < kHotkeyCount; ++i) {
                    if (i != g_rebinding && hotkeys[i].key->load() == combo) {
                        hotkeys[i].key->store(0);
                    }
                }
                hotkeys[g_rebinding].key->store(combo);
                hotkeys[g_rebinding].down = true;  // do not fire on this very press
                vr12::SaveSettings();
            }
            g_rebinding = -1;
            break;
        }
    }

    ImGui::TextWrapped("Click a key to change it, then press the new key, with Ctrl, Alt "
                       "or Shift if wanted. Esc cancels.");
    ImGui::Spacing();
    if (ImGui::BeginTable("##hotkeys", 3, ImGuiTableFlags_SizingStretchProp)) {
        for (int i = 0; i < kHotkeyCount; ++i) {
            ImGui::PushID(i);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(hotkeys[i].action);
            ImGui::TableNextColumn();
            const std::string label =
                (g_rebinding == i ? std::string("Press a key...")
                                  : HotkeyName(static_cast<HotkeyId>(i))) + "###key";
            if (ImGui::Button(label.c_str(), ImVec2(-1.0f, 0.0f))) {
                g_rebinding = i;
                for (int vk = 0; vk < 256; ++vk) {
                    wasDown[vk] = KeyIsDown(vk);  // keys already held do not count
                }
            }
            ImGui::TableNextColumn();
            if (ImGui::Button("Clear")) {
                hotkeys[i].key->store(0);
                vr12::SaveSettings();
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (ImGui::Button("Restore default keys")) {
        for (int i = 0; i < kHotkeyCount; ++i) {
            hotkeys[i].key->store(hotkeys[i].defaultKey);
        }
        g_rebinding = -1;
        vr12::SaveSettings();
    }
    ImGui::Separator();
    bool block = settings.blockInput.load();
    if (ImGui::Checkbox("While this menu is open, keep input from the game", &block)) {
        settings.blockInput.store(block);
    }
    if (ImGui::IsItemHovered() || ImGui::IsItemFocused()) {
        ImGui::SetTooltip("Controller, keyboard and mouse stop reaching the game\n"
                          "while the menu or a prompt is showing, so navigating\n"
                          "here does not also drive the game. Steering wheels\n"
                          "are not affected.");
    }
    bool pad = settings.padOpensMenu.load();
    if (ImGui::Checkbox("Both thumbsticks pressed in also open the menu", &pad)) {
        settings.padOpensMenu.store(pad);
    }
    bool padHold = settings.padHoldCentres.load();
    if (ImGui::Checkbox("Left thumbstick pressed in recenters, held in sets center", &padHold)) {
        settings.padHoldCentres.store(padHold);
    }
    if (ImGui::IsItemHovered() || ImGui::IsItemFocused()) {
        ImGui::SetTooltip("Press and let go: Recenter.\n"
                          "Hold for one second: your head's position becomes the\n"
                          "driving position. Sit back, then let go to recenter.");
    }
    bool padHud = settings.padHoldTogglesHud.load();
    if (ImGui::Checkbox("Right thumbstick held in for 1 second shows / hides the race HUD",
                        &padHud)) {
        settings.padHoldTogglesHud.store(padHud);
    }
    if (hotkeys[kKeyMenu].key->load() == 0 && !pad) {
        ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.3f, 1.0f),
                           "Nothing opens the menu any more. Bind a key before closing it.");
    }
}

// The ImGui Win32 backend reads only XInput slot 0 and re-checks it only on
// WM_DEVICECHANGE (compiled out: IMGUI_IMPL_WIN32_DISABLE_GAMEPAD). The menu
// reads every slot instead, so the pad in use works whichever slot it has.
void FeedGamepad(ImGuiIO& io) {
    XINPUT_GAMEPAD pad{};
    bool any = false;
    const auto stronger = [](SHORT a, SHORT b) { return std::abs(int(b)) > std::abs(int(a)) ? b : a; };
    for (DWORD slot = 0; slot < XUSER_MAX_COUNT; ++slot) {
        XINPUT_STATE state{};
        if (::XInputGetState(slot, &state) != ERROR_SUCCESS) continue;
        any = true;
        const XINPUT_GAMEPAD& g = state.Gamepad;
        pad.wButtons |= g.wButtons;
        pad.bLeftTrigger = std::max(pad.bLeftTrigger, g.bLeftTrigger);
        pad.bRightTrigger = std::max(pad.bRightTrigger, g.bRightTrigger);
        pad.sThumbLX = stronger(pad.sThumbLX, g.sThumbLX);
        pad.sThumbLY = stronger(pad.sThumbLY, g.sThumbLY);
        pad.sThumbRX = stronger(pad.sThumbRX, g.sThumbRX);
        pad.sThumbRY = stronger(pad.sThumbRY, g.sThumbRY);
    }
    io.BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
    if (!any) return;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    const auto button = [&](ImGuiKey key, WORD bit) { io.AddKeyEvent(key, (pad.wButtons & bit) != 0); };
    const auto analog = [&](ImGuiKey key, int value, int v0, int v1) {
        float v = float(value - v0) / float(v1 - v0);
        v = v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v;
        io.AddKeyAnalogEvent(key, v > 0.10f, v);
    };
    button(ImGuiKey_GamepadStart, XINPUT_GAMEPAD_START);
    button(ImGuiKey_GamepadBack, XINPUT_GAMEPAD_BACK);
    button(ImGuiKey_GamepadFaceLeft, XINPUT_GAMEPAD_X);
    button(ImGuiKey_GamepadFaceRight, XINPUT_GAMEPAD_B);
    button(ImGuiKey_GamepadFaceUp, XINPUT_GAMEPAD_Y);
    button(ImGuiKey_GamepadFaceDown, XINPUT_GAMEPAD_A);
    button(ImGuiKey_GamepadDpadLeft, XINPUT_GAMEPAD_DPAD_LEFT);
    button(ImGuiKey_GamepadDpadRight, XINPUT_GAMEPAD_DPAD_RIGHT);
    button(ImGuiKey_GamepadDpadUp, XINPUT_GAMEPAD_DPAD_UP);
    button(ImGuiKey_GamepadDpadDown, XINPUT_GAMEPAD_DPAD_DOWN);
    button(ImGuiKey_GamepadL1, XINPUT_GAMEPAD_LEFT_SHOULDER);
    button(ImGuiKey_GamepadR1, XINPUT_GAMEPAD_RIGHT_SHOULDER);
    button(ImGuiKey_GamepadL3, XINPUT_GAMEPAD_LEFT_THUMB);
    button(ImGuiKey_GamepadR3, XINPUT_GAMEPAD_RIGHT_THUMB);
    analog(ImGuiKey_GamepadL2, pad.bLeftTrigger, XINPUT_GAMEPAD_TRIGGER_THRESHOLD, 255);
    analog(ImGuiKey_GamepadR2, pad.bRightTrigger, XINPUT_GAMEPAD_TRIGGER_THRESHOLD, 255);
    constexpr int dz = XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE;
    analog(ImGuiKey_GamepadLStickLeft, pad.sThumbLX, -dz, -32768);
    analog(ImGuiKey_GamepadLStickRight, pad.sThumbLX, dz, 32767);
    analog(ImGuiKey_GamepadLStickUp, pad.sThumbLY, dz, 32767);
    analog(ImGuiKey_GamepadLStickDown, pad.sThumbLY, -dz, -32768);
    analog(ImGuiKey_GamepadRStickLeft, pad.sThumbRX, -dz, -32768);
    analog(ImGuiKey_GamepadRStickRight, pad.sThumbRX, dz, 32767);
    analog(ImGuiKey_GamepadRStickUp, pad.sThumbRY, dz, 32767);
    analog(ImGuiKey_GamepadRStickDown, pad.sThumbRY, -dz, -32768);
}

// Tabs, in order. LB / RB on the controller step through them.
constexpr int kTabCount = 4;
int g_currentTab = 0;
int g_tabRequest = -1;  // tab to switch to this frame, or -1

// Edge-detects the shoulder buttons while the menu is open.
void PollTabButtons() {
    static bool leftDown = false;
    static bool rightDown = false;
    bool left = false;
    bool right = false;
    for (DWORD slot = 0; slot < XUSER_MAX_COUNT; ++slot) {
        XINPUT_STATE state{};
        if (::XInputGetState(slot, &state) == ERROR_SUCCESS) {
            left |= (state.Gamepad.wButtons & XINPUT_GAMEPAD_LEFT_SHOULDER) != 0;
            right |= (state.Gamepad.wButtons & XINPUT_GAMEPAD_RIGHT_SHOULDER) != 0;
        }
    }
    if (g_visible && g_rebinding < 0) {
        if (left && !leftDown) {
            g_tabRequest = (g_currentTab + kTabCount - 1) % kTabCount;
        }
        if (right && !rightDown) {
            g_tabRequest = (g_currentTab + 1) % kTabCount;
        }
    }
    leftDown = left;
    rightDown = right;
}

// BeginTabItem that honours a pending LB / RB request and records which tab
// is showing.
bool BeginTab(const char* label, int index) {
    const bool open =
        ImGui::BeginTabItem(label, nullptr,
                            g_tabRequest == index ? ImGuiTabItemFlags_SetSelected : 0);
    if (open) {
        g_currentTab = index;
    }
    return open;
}

bool g_restartFailed = false;

void DrawMenu(const xr12::Stats& stats, const ImVec2& display) {
    ImGui::SetNextWindowPos(ImVec2(display.x * 0.5f, display.y * 0.5f), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(470.0f * g_appliedScale, 0.0f), ImGuiCond_Always);
    ImGui::Begin("ForzaMotorsportVR (" FMVR_VERSION ")###forzavr", &g_visible,
                 ImGuiWindowFlags_NoCollapse);
    if (g_centerError) {
        ImGui::TextWrapped("Could not capture or save home position. Check headset tracking and forzavr.log.");
    }

    // The credit, right-aligned in the title bar, just left of the close
    // button. Drawn by hand: a window title is a single left-aligned string.
    {
        const char* credit = "by Drowhunter";
        const ImGuiStyle& style = ImGui::GetStyle();
        const ImVec2 corner = ImGui::GetWindowPos();
        const float barHeight = ImGui::GetFrameHeight();
        const float right = corner.x + ImGui::GetWindowWidth();
        const ImVec2 at(right - barHeight - style.FramePadding.x - ImGui::CalcTextSize(credit).x,
                        corner.y + style.FramePadding.y);
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->PushClipRect(corner, ImVec2(right, corner.y + barHeight), false);
        draw->AddText(at, ImGui::GetColorU32(ImGuiCol_Text), credit);
        draw->PopClipRect();
    }

    if (ImGui::BeginTabBar("##tabs")) {
        if (BeginTab("Settings", 0)) {
            DrawSettingsTab(stats);
            ImGui::EndTabItem();
        }
        if (BeginTab("UI", 1)) {
            DrawUiTab();
            ImGui::EndTabItem();
        }
        if (BeginTab("Hotkeys", 2)) {
            DrawHotkeysTab();
            ImGui::EndTabItem();
        } else {
            g_rebinding = -1;  // left the tab mid-rebind
        }
        if (BeginTab("Debug", 3)) {
            bool devKeys = vr12::GetSettings().devKeys.load();
            if (ImGui::Checkbox("Developer keys (F1-F4 test poses, F11 frame survey)", &devKeys)) {
                vr12::GetSettings().devKeys.store(devKeys);
            }
            bool logEnabled = vr12::GetSettings().logEnabled.load();
            if (ImGui::Checkbox("Write forzavr.log (from the next start)", &logEnabled)) {
                vr12::GetSettings().logEnabled.store(logEnabled);
                vr12::SaveSettings();
            }
            if (ImGui::IsItemHovered() || ImGui::IsItemFocused()) {
                ImGui::SetTooltip("A diagnostic log in the game folder, for bug reports.\n"
                                  "Same as log = 1 in forzavr.ini.");
            }
            if (ImGui::Button("Save a picture of the 3D view")) {
                xr12::RequestMark();
            }
            if (ImGui::IsItemHovered() || ImGui::IsItemFocused()) {
                ImGui::SetTooltip("Also on a key (Hotkeys tab, F9 by default).\n"
                                  "Writes forzavr_mark_HHMMSS.bmp to the game folder\n"
                                  "and a draw survey to forzavr.log.");
            }
            ImGui::Separator();
            DrawShaderHunt();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
        g_tabRequest = -1;
    }
    ImGui::TextDisabled("LB / RB: previous / next tab");
    ImGui::Separator();
    if (ImGui::Button("Save settings")) {
        vr12::SaveSettings();
    }
    ImGui::SameLine();
    if (ImGui::Button(Labelled("Close", kKeyMenu, "close").c_str())) {
        g_visible = false;
    }
    if (g_restartFailed) {
        ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f),
                           "Could not restart automatically. Please restart the game.");
    }
    restart::DimCurrentWindow();
    ImGui::End();
    if (restart::Draw(ImVec2(display.x * 0.5f, display.y * 0.5f)) == restart::Choice::Restart) {
        g_restartFailed = !vr12::SaveSettings() ||
                          !restart::RestartGame(vr12::CurrentGame().steamAppId,
                                               vr12::CurrentGame().edition == vr12::Edition::GamePass
                                                   ? vr12::kGamePassApp
                                                   : nullptr);
    }
}

// Supersampling, chosen as pixels per degree at the centre of the view
// along the height (the game renders at most ~90.7 degrees vertically).
// Stored as the render height (render_size); the width follows the
// headset's field of view (RenderWidthFor). Applied by resizing the game's
// window.
namespace {
constexpr float kDegreesPerRadian = 57.29578f;
constexpr float kMinPpd = 10.0f;
constexpr float kMaxPpd = 50.0f;

float RenderedVerticalTan(const xr12::Stats& stats) {
    return std::tan(std::min(stats.fovVerticalDegrees, 90.7f) * 0.5f / kDegreesPerRadian);
}

float PpdForHeight(int height, const xr12::Stats& stats) {
    return 0.5f * static_cast<float>(height) / RenderedVerticalTan(stats) / kDegreesPerRadian;
}

int HeightForPpd(float ppd, const xr12::Stats& stats) {
    const float height = ppd * kDegreesPerRadian * 2.0f * RenderedVerticalTan(stats);
    return std::clamp((static_cast<int>(height + 0.5f) + 7) & ~7, 720, 8192);
}
}  // namespace

void DrawRenderSize(const xr12::Stats& stats) {
    vr12::Settings& settings = vr12::GetSettings();
    const int current = settings.renderSize.load();
    ImGui::TextUnformatted("Render resolution (supersampling)");

    // One entry per choice: 0 leaves the size to the game. With the
    // headset's field of view known the entries are pixels per degree,
    // otherwise render heights. A saved size that matches no entry is
    // listed as its own entry so the dropdown always shows the current one.
    const bool ppdKnown = stats.fovVerticalDegrees > 0.0f;
    struct Choice {
        int height;
        char label[96];
    };
    Choice choices[24];
    int count = 0;
    const auto add = [&](int height) {
        for (int i = 0; i < count; ++i) {
            if (choices[i].height == height) return;
        }
        Choice& c = choices[count++];
        c.height = height;
        if (height == 0) {
            std::snprintf(c.label, sizeof(c.label), "Leave it to the game");
        } else if (ppdKnown) {
            std::snprintf(c.label, sizeof(c.label), "%.0f pixels per degree  (%d x %d)",
                          PpdForHeight(height, stats), RenderWidthFor(height, stats), height);
        } else {
            std::snprintf(c.label, sizeof(c.label), "%d pixels high", height);
        }
    };
    add(0);
    if (ppdKnown) {
        for (int ppd = static_cast<int>(kMinPpd); ppd <= static_cast<int>(kMaxPpd); ppd += 5) {
            add(HeightForPpd(static_cast<float>(ppd), stats));
        }
    } else {
        for (const int height : {1440, 1800, 2160, 2520, 2880, 3240, 3600, 4320, 5040, 5760}) {
            add(height);
        }
    }
    int selected = -1;
    for (int i = 0; i < count; ++i) {
        if (choices[i].height == current) selected = i;
    }
    if (selected < 0) {
        add(current);
        selected = count - 1;
        if (ppdKnown) {
            std::snprintf(choices[selected].label, sizeof(choices[selected].label),
                          "%.1f pixels per degree  (%d x %d, custom)",
                          PpdForHeight(current, stats), RenderWidthFor(current, stats), current);
        }
    }
    std::sort(choices + 1, choices + count,
              [](const Choice& l, const Choice& r) { return l.height < r.height; });
    for (int i = 0; i < count; ++i) {
        if (choices[i].height == current) selected = i;
    }

    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::BeginCombo("##rendersize", choices[selected].label)) {
        for (int i = 0; i < count; ++i) {
            const bool isSelected = i == selected;
            if (ImGui::Selectable(choices[i].label, isSelected) && !isSelected) {
                const int chosen = choices[i].height;
                settings.renderSize.store(chosen);
                if (chosen != 0) vr12::ApplyRenderSize(chosen);
                vr12::SaveSettings();
                restart::Prompt("Render resolution");
            }
            if (isSelected) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    guides::Resolution upscale;
    if (guides::CurrentResolution(&upscale)) {
        const float percent = upscale.outputWidth
            ? 100.0f * static_cast<float>(upscale.inputWidth) / upscale.outputWidth : 0.0f;
        ImGui::Text("DLSS renders %u x %u (%.0f%%), upscaled to %u x %u", upscale.inputWidth,
                    upscale.inputHeight, percent, upscale.outputWidth, upscale.outputHeight);
        // The game renders at its own resolution setting. The Steam copy's is
        // set by the mod; the Game Pass copy's has to be set in the game.
        if (stats.width != 0 &&
            (upscale.outputWidth != stats.width || upscale.outputHeight != stats.height)) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.8f, 0.3f, 1.0f));
            ImGui::TextWrapped("The game renders at %u x %u instead of %u x %u: in the game's "
                               "Video settings set Display mode Windowed and Resolution %u x %u.",
                               upscale.outputWidth, upscale.outputHeight, stats.width,
                               stats.height, stats.width, stats.height);
            ImGui::PopStyleColor();
        }
    }
    if (current != 0 &&
        (static_cast<unsigned>(RenderWidthFor(current, stats)) != stats.width ||
         static_cast<unsigned>(current) != stats.height)) {
        ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.3f, 1.0f), "Restart the game to apply.");
    }
}

// Seat (driving position) steps: buttons on the Settings tab and hotkeys,
// both repeating while held. seat_x is right, seat_y up, seat_z back.
constexpr float kSeatStep = 0.01f;  // metres

void StepSeat(int axis, float delta) {
    vr12::Settings& settings = vr12::GetSettings();
    std::atomic<float>* value = axis == 0 ? &settings.seatX
                                : axis == 1 ? &settings.seatY
                                            : &settings.seatZ;
    value->store(std::clamp(value->load() + delta, -2.0f, 2.0f));
}

void DrawSeatButtons() {
    struct Step {
        const char* text;
        HotkeyId key;
        const char* id;
        int axis;
        float delta;
    };
    static const Step steps[] = {
        {"Forward", kKeySeatForward, "seatfwd", 2, -kSeatStep},
        {"Back", kKeySeatBack, "seatback", 2, kSeatStep},
        {"Up", kKeySeatUp, "seatup", 1, kSeatStep},
        {"Down", kKeySeatDown, "seatdown", 1, -kSeatStep},
        {"Right", kKeySeatRight, "seatright", 0, kSeatStep},
        {"Left", kKeySeatLeft, "seatleft", 0, -kSeatStep},
    };
    bool changed = false;
    static bool held = false;
    bool anyActive = false;
    ImGui::PushItemFlag(ImGuiItemFlags_ButtonRepeat, true);
    for (size_t i = 0; i < std::size(steps); ++i) {
        // One row per axis: "Seat" + the two directions.
        if (i % 2 == 0) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("Seat");
        }
        ImGui::SameLine();
        if (ImGui::Button(Labelled(steps[i].text, steps[i].key, steps[i].id).c_str())) {
            StepSeat(steps[i].axis, steps[i].delta);
            changed = true;
        }
        anyActive |= ImGui::IsItemActive();
    }
    ImGui::PopItemFlag();
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Moves your view 1 cm per click (hold to repeat).");
    }
    if (changed) held = true;
    if (held && !anyActive) {
        held = false;
        vr12::SaveSettings();
    }
}

// The seat hotkeys: a step on the press, then repeating after 0.4 s.
void PollSeatKeys() {
    static const struct {
        HotkeyId key;
        int axis;
        float delta;
    } keys[] = {
        {kKeySeatUp, 1, kSeatStep},       {kKeySeatDown, 1, -kSeatStep},
        {kKeySeatRight, 0, kSeatStep},    {kKeySeatLeft, 0, -kSeatStep},
        {kKeySeatForward, 2, -kSeatStep}, {kKeySeatBack, 2, kSeatStep},
    };
    static ULONGLONG downSince[std::size(keys)] = {};
    static ULONGLONG lastStep[std::size(keys)] = {};
    static bool dirty = false;
    const ULONGLONG now = ::GetTickCount64();
    bool anyDown = false;
    for (size_t i = 0; i < std::size(keys); ++i) {
        const int combo = Hotkeys()[keys[i].key].key->load();
        const bool down = combo != 0 && g_rebinding < 0 && ComboDown(combo);
        anyDown |= down;
        if (!down) {
            downSince[i] = 0;
            continue;
        }
        if (downSince[i] == 0) {
            downSince[i] = lastStep[i] = now;
            StepSeat(keys[i].axis, keys[i].delta);
            dirty = true;
        } else if (now - downSince[i] >= 400 && now - lastStep[i] >= 50) {
            lastStep[i] = now;
            StepSeat(keys[i].axis, keys[i].delta);
            dirty = true;
        }
    }
    if (dirty && !anyDown) {
        dirty = false;
        vr12::SaveSettings();
    }
}

void DrawSettingsTab(const xr12::Stats& stats) {
    vr12::Settings& settings = vr12::GetSettings();
    ImGui::Text("Headset: %s", !stats.sessionRunning ? "not active"
                               : stats.immersive && stats.mono ? "immersive mono (on track)"
                               : stats.immersive    ? "immersive stereo (on track)"
                                                    : "virtual screen (menus)");
    if (stats.fovHorizontalDegrees > 0.0f) {
        ImGui::Text("Game resolution: %u x %u  (%.1f pixels per degree)", stats.width,
                    stats.height, PpdForHeight(static_cast<int>(stats.height), stats));
    } else {
        ImGui::Text("Game resolution: %u x %u", stats.width, stats.height);
    }
    DrawRenderSize(stats);
    if (stats.fovHorizontalDegrees > 0.0f) {
        ImGui::Text("Rendered field of view: %.0f x %.0f degrees", stats.fovHorizontalDegrees,
                    stats.fovVerticalDegrees);
    }
    if (ImGui::Button(Labelled("Recenter", kKeyRecentre, "recentre").c_str())) {
        OnRecentrePressed();
    }
    ImGui::SameLine();
    if (ImGui::Button(Labelled("Set center", kKeySetCentre, "setcentre").c_str())) {
        OnSetCentrePressed();
    }
    if (ImGui::IsItemHovered() || ImGui::IsItemFocused()) {
        ImGui::SetTooltip("Sets your driving position, in two steps.\n"
                          "Press once, move your real head to where the driver's\n"
                          "head should be, and press again. Then sit back and\n"
                          "press Recenter. Only position is taken; the\n"
                          "view is not rotated.");
    }
    ImGui::SameLine();
    if (ImGui::Button(Labelled("Reset center", kKeyResetCentre, "resetcentre").c_str())) {
        OnResetCentrePressed();
    }
    ImGui::Text("Driving position offset: %.2f right, %.2f up, %.2f forward (m)",
                settings.seatX.load(), settings.seatY.load(), -settings.seatZ.load());
    DrawSeatButtons();
    bool recentreOnStart = settings.recentreOnStart.load();
    if (ImGui::Checkbox("Recenter automatically when the game starts", &recentreOnStart)) {
        settings.recentreOnStart.store(recentreOnStart);
    }
    if (ImGui::IsItemHovered() || ImGui::IsItemFocused()) {
        ImGui::SetTooltip("Off: restore your saved recenter position and heading.\n"
                          "A runtime playspace reset may require recentering again.");
    }
    ImGui::Separator();

    SliderWithInput("World scale (game units per metre)", settings.unitsPerMetre, 1.0f, 0.5f, 2.0f,
                    "%.3f");
    SliderWithInput("Field of view scale", settings.fovScale, 1.0f, 0.5f, 1.3f, "%.3f");
    bool centreView = settings.centreView.load();
    if (ImGui::Checkbox("Centre the view vertically", &centreView)) {
        settings.centreView.store(centreView);
        vr12::SaveSettings();
    }
    if (ImGui::IsItemHovered() || ImGui::IsItemFocused()) {
        ImGui::SetTooltip("The game cannot render as tall a view as most headsets show.\n"
                          "On: the gap is split between the top and the bottom.\n"
                          "Off: the view is centred straight ahead and the whole gap\n"
                          "is a black bar at the bottom.");
    }
    int renderMode = settings.renderMode.load();
    const char* renderModes[] = {"Alternate eye (stereo)", "Mono (both eyes, full rate)"};
    if (ImGui::Combo("Render mode", &renderMode, renderModes, 2)) {
        settings.renderMode.store(renderMode);
    }
    if (ImGui::IsItemHovered() || ImGui::IsItemFocused()) {
        ImGui::SetTooltip("Alternate eye: one eye per frame, left then right -- real depth,\n"
                          "each eye at half the frame rate.\n"
                          "Mono: one picture from between the eyes, shown to both, every\n"
                          "frame -- no depth, but smooth and no eye-to-eye shimmer.");
    }
    ImGui::Separator();

    // Frame generation: off, PureDark AFW or OFXR AER. AFW fills the stale
    // eye itself; OFXR AER needs plain alternate eyes, so only one runs.
    // OFXR picks its OpenXR layer at start, hence the restart.
    const bool afwGame = vr12::AfwSupportedGame();
    const bool pluginAvailable = afwGame && xr12::AfwPlugin::Available();
    // Depth and motion come from the game's own DLSS, through Streamline
    // (integrations/streamline_guides.cpp).
    const bool guidesAvailable = guides::Hooked();
    const bool afwAvailable = afwGame && guidesAvailable && pluginAvailable;
    const int startedMode = settings.ofxrEnabled.load() ? vr12::kFrameGenOfxrAer : -1;
    int frameGeneration = settings.frameGeneration.load();
    const char* frameGenerations[] = {"Off", "AFW (PureDark)", "OFXR AER (next start)"};
    if (ImGui::BeginCombo("Frame generation", frameGenerations[frameGeneration])) {
        for (int mode = vr12::kFrameGenOff; mode <= vr12::kFrameGenOfxrAer; ++mode) {
            if (mode == vr12::kFrameGenAfw && !afwGame) continue;
            ImGui::BeginDisabled(mode == vr12::kFrameGenAfw && !afwAvailable);
            if (ImGui::Selectable(frameGenerations[mode], mode == frameGeneration) &&
                mode != frameGeneration) {
                const bool restartNeeded = (mode == vr12::kFrameGenOfxrAer) !=
                                           (startedMode == vr12::kFrameGenOfxrAer);
                vr12::SetFrameGeneration(mode);
                frameGeneration = settings.frameGeneration.load();
                if (vr12::SaveSettings() && restartNeeded) restart::Prompt("Frame generation");
            }
            ImGui::EndDisabled();
            if (mode == vr12::kFrameGenAfw &&
                (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) || ImGui::IsItemFocused())) {
                ImGui::BeginTooltip();
                if (!pluginAvailable) {
                    ImGui::TextUnformatted("PDAFWPlugin.dll is missing. Put it in THIRD_PARTY\\PureDarkAFW\n"
                        "or beside the game's executable (from PureDark's AFW release).");
                }
                ImGui::Text("Depth and motion: %s", guides::SourceText());
                ImGui::TextUnformatted("Requires DLSS on in the game's video options (NVIDIA),\n"
                    "PDAFWPlugin.dll, alternate-eye rendering, a head-tracked cockpit\n"
                    "and HUD mode Panel or Hidden.\n"
                    "Windscreen/glass and temporal artifacts remain possible.");
                ImGui::EndTooltip();
            }
        }
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered() || ImGui::IsItemFocused()) {
        ImGui::SetTooltip("Off: plain alternate eyes.\n"
                          "AFW: PureDark's warp fills the other eye every frame.\n"
                          "OFXR AER: OFXR-Bridge 0.4 builds both eyes at one moment from\n"
                          "left/right pairs, colour only. Needs the OFXR folder\n"
                          "and a game restart. Turn the runtime's motion smoothing and the\n"
                          "game's own DLSS frame generation off.");
    }
    if (frameGeneration == vr12::kFrameGenAfw && settings.afwEnabled.load()) {
        // Which frames the plugin makes the other eye from (afw_mode).
        int mode = settings.afwMode.load();
        ImGui::TextUnformatted("AFW source:");
        ImGui::SameLine();
        if (ImGui::RadioButton("Other eye", mode == 1)) mode = 1;
        ImGui::SameLine();
        if (ImGui::RadioButton("Previous frame", mode == 2)) mode = 2;
        ImGui::SameLine();
        if (ImGui::RadioButton("Combined", mode == 3)) mode = 3;
        if (mode != settings.afwMode.load()) {
            settings.afwMode.store(mode);
            vr12::SaveSettings();
        }
        // Live: the plugin gets the near plane with every frame.
        float nearPlane = settings.afwNear.load();
        if (ImGui::SliderFloat("AFW depth near plane", &nearPlane, 0.0f, 1.0f,
                               nearPlane <= 0.0f ? "from DLSS" : "%.2f")) {
            settings.afwNear.store(nearPlane < 0.01f ? 0.0f : nearPlane);
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) vr12::SaveSettings();
        if (ImGui::IsItemHovered() || ImGui::IsItemFocused()) {
            ImGui::SetTooltip("The near plane AFW uses to read the depth buffer.\n"
                              "Left end (recommended): the value the game gives DLSS (0.1),\n"
                              "which matches the game's own depth projection.");
        }
        ImGui::TextWrapped("AFW: %s", xr12::AfwStatus());
    } else if (frameGeneration == vr12::kFrameGenAfw && startedMode == vr12::kFrameGenOfxrAer) {
        ImGui::TextWrapped("AFW starts after the restart (OFXR AER is running).");
    }
    if (frameGeneration == vr12::kFrameGenOfxrAer || startedMode == vr12::kFrameGenOfxrAer) {
        ImGui::TextWrapped("OFXR: %s", stats.ofxrStatus);
    }
    if (frameGeneration == vr12::kFrameGenOfxrAer) {
        int backend = settings.ofxrBackend.load();
        const char* backends[] = {"FidelityFX", "NVIDIA optical flow"};
        if (ImGui::Combo("Optical-flow backend", &backend, backends, 2)) {
            settings.ofxrBackend.store(backend);
            if (vr12::SaveSettings()) restart::Prompt("OFXR backend");
        }
        int scale = settings.ofxrScale.load();
        const char* scales[] = {"100%", "75%", "50%", "25%"};
        if (ImGui::Combo("Optical-flow input scale", &scale, scales, 4)) {
            settings.ofxrScale.store(scale);
            if (vr12::SaveSettings()) restart::Prompt("OFXR input scale");
        }
        ImGui::TextWrapped("AER at 2X. Uses fresh left/right pairs; mono, game menus and center "
                           "prompts bypass generation. Smoothness and latency need a headset test.");
    }
    ImGui::Separator();

    bool showStats = settings.showStats.load();
    if (ImGui::Checkbox("Show performance", &showStats)) {
        settings.showStats.store(showStats);
    }
    bool mirror = settings.mirrorDesktop.load();
    if (ImGui::Checkbox("Show the game in the desktop window", &mirror)) {
        settings.mirrorDesktop.store(mirror);
    }
    if (ImGui::IsItemHovered() || ImGui::IsItemFocused()) {
        ImGui::SetTooltip("On track the desktop window normally shows only the HUD on black.\n"
                          "This copies the left eye's view into it (without the HUD).");
    }
    ImGui::Indent();
    ImGui::TextDisabled("(turning off can help performance)");
    ImGui::Unindent();
    bool runUnfocused = settings.runUnfocused.load();
    if (ImGui::Checkbox("Keep running when the window loses focus", &runUnfocused)) {
        settings.runUnfocused.store(runUnfocused);
        g_runUnfocused = runUnfocused;
    }
}

// The UI tab: where the menu screen and the race HUD sit, and how big this
// menu is.
void DrawUiTab() {
    vr12::Settings& settings = vr12::GetSettings();
    SliderWithInput("Menu screen distance (m)", settings.screenDistance, 1.9f, 0.8f, 6.0f, "%.2f");
    SliderWithInput("Menu screen width (m)", settings.screenWidth, 3.0f, 1.0f, 8.0f, "%.2f");
    SliderWithInput("Menu size", settings.menuScale, 1.0f, 0.4f, 2.0f, "%.2f");

    // Mixed Reality: the background colour, as a swatch that opens a picker
    // and red / green / blue fields (0-255).
    ImGui::Separator();
    bool mixedReality = settings.mixedReality.load();
    if (ImGui::Checkbox("Mixed Reality", &mixedReality)) {
        settings.mixedReality.store(mixedReality);
    }
    if (ImGui::IsItemHovered() || ImGui::IsItemFocused()) {
        ImGui::SetTooltip("Off: the background is black. The colour below is kept.");
    }
    ImGui::BeginDisabled(!mixedReality);
    ImGui::Dummy(ImVec2(0.0f, ImGui::GetStyle().ItemSpacing.y * 0.6f));
    ImGui::TextUnformatted("Background colour");
    const unsigned colour = settings.backgroundColour.load() & 0xFFFFFF;
    float rgb[3] = {static_cast<float>((colour >> 16) & 0xFF) / 255.0f,
                    static_cast<float>((colour >> 8) & 0xFF) / 255.0f,
                    static_cast<float>(colour & 0xFF) / 255.0f};
    const float side = ImGui::GetFrameHeight();
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.7f);
    if (ImGui::ColorEdit3("##background", rgb,
                          ImGuiColorEditFlags_DisplayRGB | ImGuiColorEditFlags_Uint8 |
                              ImGuiColorEditFlags_NoLabel)) {
        const auto byte = [](float c) {
            return static_cast<unsigned>(c <= 0.0f ? 0.0f : (c >= 1.0f ? 255.0f : c * 255.0f + 0.5f));
        };
        settings.backgroundColour.store((byte(rgb[0]) << 16) | (byte(rgb[1]) << 8) | byte(rgb[2]));
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("What you see around the menu or virtual screen.\n"
                          "Virtual Desktop can turn one colour into passthrough;\n"
                          "set the same colour here for a mixed-reality view.");
    }
    if (colour != 0) {
        ImGui::SameLine();
        if (ReloadButton("##resetbackground", side)) {
            settings.backgroundColour.store(0);
        }
        if (ImGui::IsItemHovered() || ImGui::IsItemFocused()) {
            ImGui::SetTooltip("Reset to default (0, 0, 0)");
        }
    }
    ImGui::EndDisabled();
    ImGui::Separator();
    ImGui::TextUnformatted("Race HUD");
    int hudMode = settings.hudMode.load();
    bool hudChanged = ImGui::RadioButton("In the corners", &hudMode, 0);
    ImGui::SameLine();
    hudChanged |= ImGui::RadioButton("Panel", &hudMode, 1);
    ImGui::SameLine();
    hudChanged |=
        ImGui::RadioButton(Labelled("Hidden", kKeyToggleHud, "hudhidden").c_str(), &hudMode, 2);
    if (ImGui::IsItemHovered() || ImGui::IsItemFocused()) {
        ImGui::SetTooltip("No HUD while racing. The pause menu and the game's\n"
                          "other menus are still shown. The key switches between\n"
                          "this and the mode used before.");
    }
    if (hudChanged) {
        settings.hudMode.store(hudMode);
        if (hudMode != 2) {
            settings.hudShownMode.store(hudMode);
        }
    }
    if (hudMode == 1) {
        SliderWithInput("HUD panel distance (m)", settings.hudDistance, 0.64f, 0.4f, 4.0f, "%.2f");
        SliderWithInput("HUD panel width (m)", settings.hudWidth, 1.34f, 0.3f, 4.0f, "%.2f");
        SliderWithInput("HUD panel height (m)", settings.hudHeight, 0.06f, -1.0f, 1.0f, "%.2f");
    }
}

// The overlay's own render target, for when it must not be part of the
// backbuffer (see OverlayTexture in the header).
ID3D12Resource* g_texture = nullptr;
D3D12_RESOURCE_DESC g_textureDesc{};
bool g_drawnToTexture = false;

bool EnsureTexture(const D3D12_RESOURCE_DESC& backbufferDesc) {
    if (g_texture != nullptr && g_textureDesc.Width == backbufferDesc.Width &&
        g_textureDesc.Height == backbufferDesc.Height) {
        return true;
    }
    // A previous texture may still be referenced by a frame in flight; it is
    // leaked rather than released under the GPU (resizes are rare).
    g_texture = nullptr;
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc = backbufferDesc;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    D3D12_CLEAR_VALUE clear{};
    clear.Format = desc.Format;
    if (FAILED(g_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                 D3D12_RESOURCE_STATE_RENDER_TARGET, &clear,
                                                 IID_PPV_ARGS(&g_texture)))) {
        return false;
    }
    g_textureDesc = backbufferDesc;
    return true;
}

// Records and submits the current ImGui draw data into `target`. A backbuffer
// arrives in PRESENT and is returned to it; our own texture lives in
// RENDER_TARGET and is cleared to transparent first.
void Draw(ID3D12Resource* target, bool isBackbuffer, ID3D12CommandQueue* queue) {
    // The allocator can only be reset once the previous list has run.
    if (g_fence->GetCompletedValue() < g_fenceValue) {
        g_fence->SetEventOnCompletion(g_fenceValue, g_fenceEvent);
        ::WaitForSingleObject(g_fenceEvent, 1000);
    }

    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = g_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    g_device->CreateRenderTargetView(target, nullptr, rtv);

    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = target;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;

    g_allocator->Reset();
    g_list->Reset(g_allocator, nullptr);
    if (isBackbuffer) {
        g_list->ResourceBarrier(1, &barrier);
    } else {
        const FLOAT transparent[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        g_list->ClearRenderTargetView(rtv, transparent, 0, nullptr);
    }
    g_list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    g_list->SetDescriptorHeaps(1, &g_srvHeap);
    ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), g_list);
    if (isBackbuffer) {
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
        g_list->ResourceBarrier(1, &barrier);
    }
    g_list->Close();

    ID3D12CommandList* lists[] = {g_list};
    queue->ExecuteCommandLists(1, lists);
    queue->Signal(g_fence, ++g_fenceValue);
}

ID3D12Resource* CurrentBackbuffer(IDXGISwapChain* swapChain) {
    IDXGISwapChain3* swapChain3 = nullptr;
    ID3D12Resource* backbuffer = nullptr;
    if (SUCCEEDED(swapChain->QueryInterface(IID_PPV_ARGS(&swapChain3)))) {
        swapChain3->GetBuffer(swapChain3->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&backbuffer));
        swapChain3->Release();
    }
    return backbuffer;
}

}  // namespace

ID3D12Resource* OverlayTexture() {
    return g_drawnToTexture ? g_texture : nullptr;
}

bool CenterPromptActive() {
    return g_centreGuide != CentreGuide::Idle;
}

void RenderOverlayForMonitor(IDXGISwapChain* swapChain, ID3D12CommandQueue* queue) {
    if (!g_drawnToTexture || swapChain == nullptr || queue == nullptr) {
        return;
    }
    ID3D12Resource* backbuffer = CurrentBackbuffer(swapChain);
    if (backbuffer != nullptr) {
        if (backbuffer->GetDesc().Format == g_format) {
            Draw(backbuffer, true, queue);
        }
        backbuffer->Release();
    }
}

void RenderOverlay(IDXGISwapChain* swapChain, ID3D12CommandQueue* queue) {
    // The mod's own controller reads (the menu toggle, ImGui navigation) must
    // see the real state even while the game is being shown a blank one.
    const hooks12::InputBlockBypass bypass;
    g_drawnThisFrame = false;
    g_drawnToTexture = false;
    if (swapChain == nullptr || queue == nullptr || g_state == State::Failed) {
        return;
    }
    if (g_state == State::Uninitialised) {
        g_state = Initialise(swapChain, queue) ? State::Ready : State::Failed;
        if (g_state == State::Failed) {
            GVR_ERROR("overlay initialisation failed; no in-game menu");
            return;
        }
    }

    {
        static ULONGLONG nextWindowCheck = 0;
        const ULONGLONG now = ::GetTickCount64();
        if (now >= nextWindowCheck) {
            nextWindowCheck = now + 1000;
            DXGI_SWAP_CHAIN_DESC desc{};
            if (SUCCEEDED(swapChain->GetDesc(&desc))) {
                SizeWindowForRender(desc);
            } else {
                GVR_WARN("overlay: could not read swapchain size for desktop window");
            }
        }
    }

    PollTabButtons();
    if (TogglePressed()) {
        g_visible = !g_visible;
        GVR_INFO("overlay: menu %s", g_visible ? "opened" : "closed");
        if (!g_visible) {
            vr12::SaveSettings();
        }
    }
    // Also on a key, so a survey can be taken without the overlay in the frame.
    static bool surveyKeyDown = false;
    const bool surveyKey =
        vr12::GetSettings().devKeys.load() && (::GetAsyncKeyState(VK_F11) & 0x8000) != 0;
    if (surveyKey && !surveyKeyDown) {
        hooks12::RequestHudSurvey();
    }
    surveyKeyDown = surveyKey;
    static bool probeKeyDown = false;
    const bool probeKey = vr12::GetSettings().devKeys.load() && KeyIsDown(VK_CONTROL) &&
                          KeyIsDown(VK_F12);
    if (probeKey && !probeKeyDown) {
        hooks12::CycleHudProbe();
    }
    probeKeyDown = probeKey;

    PollCenterKey();
    if (HotkeyPressed(kKeySetCentre)) {
        CaptureCenter();
        g_centreGuide = CentreGuide::Idle;
        if (g_centerError) g_visible = true;
    }
    if (HotkeyPressed(kKeyResetCentre)) {
        OnResetCentrePressed();
    }
    if (HotkeyPressed(kKeyToggleHud)) {
        OnToggleHudPressed();
    }
    PollSeatKeys();
    if (HotkeyPressed(kKeyPicture)) {
        xr12::RequestMark();
    }
    PollLeftStick();
    PollRightStick();

    const bool showStats = vr12::GetSettings().showStats.load();
    const bool guiding = g_centreGuide != CentreGuide::Idle;
    const bool prompting = guiding && g_centreGuide != CentreGuide::HoldSitBack;
    g_guideOpen = guiding;
    g_blockingInput = (g_visible || guiding) && vr12::GetSettings().blockInput.load();
    hooks12::SetInputBlocked(g_blockingInput);
    hooks12::SetGamepadBlocked(g_blockingInput || vr12::GetSettings().padBlockTest.load());
    {
        // Controllers the game learned of through events: wrap their readings
        // too (about once a second).
        static unsigned frames = 0;
        if (frames++ % 90 == 0) hooks12::RefreshGamepadHooks();
    }
    if (!g_visible && !showStats && !guiding) {
        return;
    }

    IDXGISwapChain3* swapChain3 = nullptr;
    if (FAILED(swapChain->QueryInterface(IID_PPV_ARGS(&swapChain3)))) {
        return;
    }
    ID3D12Resource* backbuffer = nullptr;
    const HRESULT hr =
        swapChain3->GetBuffer(swapChain3->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&backbuffer));
    swapChain3->Release();
    if (FAILED(hr)) {
        return;
    }
    const D3D12_RESOURCE_DESC desc = backbuffer->GetDesc();
    if (desc.Format != g_format) {
        static bool logged = false;
        if (!logged) {
            logged = true;
            GVR_WARN("overlay: backbuffer format %d, pipeline built for %d: not drawn",
                     desc.Format, g_format);
        }
        backbuffer->Release();
        return;  // the pipeline was built for the format seen at start-up
    }

    ApplyScale(static_cast<float>(desc.Width), static_cast<float>(desc.Height));
    ImGui_ImplDX12_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGuiIO& io = ImGui::GetIO();
    FeedGamepad(io);
    // The window's client area and the backbuffer can differ in size.
    io.DisplaySize = ImVec2(static_cast<float>(desc.Width), static_cast<float>(desc.Height));
    g_backbufferWidth = static_cast<UINT>(desc.Width);
    g_backbufferHeight = desc.Height;
    io.MouseDrawCursor = (g_visible && !guiding) || prompting;
    ImGui::NewFrame();

    const xr12::Stats stats = xr12::GetStats();
    if (showStats && !guiding) {
        DrawStats(stats, io.DisplaySize);
    }
    if (guiding) {
        DrawCentreGuide(io.DisplaySize);
    }
    // The menu steps aside while the Set centre prompt is up.
    if (g_visible && g_centreGuide == CentreGuide::Idle) {
        DrawMenu(stats, io.DisplaySize);
        if (!g_visible) {
            vr12::SaveSettings();  // closed from its own button
        }
    }
    ImGui::Render();
    if (xr12::WantHudSplit() && EnsureTexture(desc)) {
        Draw(g_texture, false, queue);
        g_drawnToTexture = true;
    } else {
        Draw(backbuffer, true, queue);
    }
    g_drawnThisFrame = true;
    backbuffer->Release();
}

bool WantedRenderSize(unsigned* width, unsigned* height) {
    const vr12::Settings& settings = vr12::GetSettings();
    const int side = settings.renderSize.load();
    if (side <= 0) return false;
    if (g_targetClientWidth > 0 && g_targetClientHeight > 0) {
        *width = static_cast<unsigned>(g_targetClientWidth);
        *height = static_cast<unsigned>(g_targetClientHeight);
        return true;
    }
    // Before the headset reports its field of view: the remembered one.
    xr12::Stats remembered{};
    remembered.fovHorizontalDegrees = settings.headsetFovH.load();
    remembered.fovVerticalDegrees = settings.headsetFovV.load();
    if (remembered.fovHorizontalDegrees <= 0.0f || remembered.fovVerticalDegrees <= 0.0f) {
        // First start: no headset seen yet. Square until the headset's field of
        // view is known (saved, used from the next start).
        *width = static_cast<unsigned>(side);
        *height = static_cast<unsigned>(side);
        return true;
    }
    *width = static_cast<unsigned>(RenderWidthFor(side, remembered));
    *height = static_cast<unsigned>(side);
    return true;
}

}  // namespace fmvr::ui12
