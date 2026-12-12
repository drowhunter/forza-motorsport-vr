// Virtual window: the game is told its window is the headset's render size.
// Only the executable's own imports are redirected, so the mod, DXGI and
// Windows still see the real window. See window_spoof.h.

#include "hooks/window_spoof.h"

#include <atomic>

#include "common/import_hook.h"
#include "common/util/log.h"
#include "ui/overlay12.h"
#include "vr12_settings.h"

namespace fmvr::hooks12 {
namespace {

using PFN_GetClientRect = BOOL(WINAPI*)(HWND, LPRECT);
using PFN_GetWindowRect = BOOL(WINAPI*)(HWND, LPRECT);

PFN_GetClientRect g_getClientRect = nullptr;
PFN_GetWindowRect g_getWindowRect = nullptr;
std::atomic<bool> g_active{false};
std::atomic<int> g_logged{0};

bool LogThis() {
    return g_logged.fetch_add(1, std::memory_order_relaxed) < 30;
}

BOOL WINAPI GetClientRectDetour(HWND window, LPRECT rect) {
    const BOOL result = g_getClientRect(window, rect);
    int width = 0;
    int height = 0;
    if (!result || rect == nullptr || !IsGameWindow(window) || ::IsIconic(window) ||
        !VirtualClientSize(&width, &height)) {
        return result;
    }
    if (LogThis() && (rect->right != width || rect->bottom != height)) {
        GVR_INFO("virtual window: GetClientRect %ldx%ld -> %dx%d", rect->right, rect->bottom,
                 width, height);
    }
    rect->left = 0;
    rect->top = 0;
    rect->right = width;
    rect->bottom = height;
    return result;
}

BOOL WINAPI GetWindowRectDetour(HWND window, LPRECT rect) {
    const BOOL result = g_getWindowRect(window, rect);
    int width = 0;
    int height = 0;
    RECT client{};
    if (!result || rect == nullptr || !IsGameWindow(window) || ::IsIconic(window) ||
        !VirtualClientSize(&width, &height) || !::GetClientRect(window, &client)) {
        return result;
    }
    // The real frame around the virtual client area.
    const LONG frameWidth = (rect->right - rect->left) - client.right;
    const LONG frameHeight = (rect->bottom - rect->top) - client.bottom;
    const RECT real = *rect;
    rect->right = rect->left + frameWidth + width;
    rect->bottom = rect->top + frameHeight + height;
    if (LogThis() && (real.right != rect->right || real.bottom != rect->bottom)) {
        GVR_INFO("virtual window: GetWindowRect %ldx%ld -> %ldx%ld", real.right - real.left,
                 real.bottom - real.top, rect->right - rect->left, rect->bottom - rect->top);
    }
    return result;
}

template <typename Fn>
bool Redirect(const char* name, Fn* original, Fn detour) {
    void** slot = FindImportSlot(::GetModuleHandleW(nullptr), "USER32.dll", name);
    if (slot == nullptr) {
        GVR_WARN("virtual window: the game does not import %s", name);
        return false;
    }
    *original = reinterpret_cast<Fn>(*slot);
    if (!WriteImport(slot, reinterpret_cast<void*>(detour))) {
        GVR_WARN("virtual window: could not redirect %s", name);
        *original = nullptr;
        return false;
    }
    return true;
}

}  // namespace

bool IsGameWindow(HWND window) {
    if (window == nullptr || ::GetAncestor(window, GA_ROOT) != window) return false;
    DWORD process = 0;
    ::GetWindowThreadProcessId(window, &process);
    return process == ::GetCurrentProcessId();
}

bool WindowSpoofActive() {
    return g_active.load();
}

// The game picks its size once, at start-up, from the display modes it is
// shown, so the first size handed out holds for the session: a new
// render_size or headset field of view applies at the next start.
std::atomic<unsigned> g_latched{0};  // width << 16 | height

bool VirtualClientSize(int* width, int* height) {
    if (!g_active.load()) return false;
    unsigned latched = g_latched.load();
    if (latched == 0) {
        unsigned w = 0;
        unsigned h = 0;
        if (!ui12::WantedRenderSize(&w, &h) || w == 0 || h == 0 || w > 0xFFFF || h > 0xFFFF) {
            return false;
        }
        unsigned expected = 0;
        if (g_latched.compare_exchange_strong(expected, (w << 16) | h)) {
            GVR_INFO("virtual window: render size %ux%u for this session", w, h);
        }
        latched = g_latched.load();
    }
    *width = static_cast<int>(latched >> 16);
    *height = static_cast<int>(latched & 0xFFFF);
    return true;
}

void InstallWindowSpoof() {
    if (!vr12::GetSettings().virtualWindow.load()) {
        GVR_WARN("virtual_window = 0: the game renders at its real window size");
        return;
    }
    if (vr12::GetSettings().renderSize.load() <= 0) {
        GVR_INFO("virtual window: render_size = 0, the game keeps its own size");
        return;
    }
    const bool client = Redirect("GetClientRect", &g_getClientRect, &GetClientRectDetour);
    const bool window = Redirect("GetWindowRect", &g_getWindowRect, &GetWindowRectDetour);
    g_active.store(client || window);

    GVR_INFO("virtual window: %s (GetClientRect %s, GetWindowRect %s)",
             g_active.load() ? "on" : "off", client ? "redirected" : "not imported",
             window ? "redirected" : "not imported");
}

}  // namespace fmvr::hooks12
