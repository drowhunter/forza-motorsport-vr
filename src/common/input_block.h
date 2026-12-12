#pragma once

#include <windows.h>
#include <unknwn.h>

namespace fmvr::hooks12 {

// Keeps controller input away from the game while the mod's menu is open, so
// that navigating the menu with the d-pad does not also drive the game's own
// menus or the car.
//
// XInputGetState in xinput1_4.dll is patched in place to jump to a wrapper,
// which reports a controller with nothing pressed while blocking is on. (An
// import-table redirect in the game's executable was tried first and had no
// effect: the game does not call through that table.) The patch affects every
// caller in the process, the mod and Dear ImGui included, so the mod's own
// reads are made inside an InputBlockBypass.
//
// Keyboard and mouse are blocked separately, in the overlay's window
// procedure. Wheels and other DirectInput devices are not blocked.
bool InstallInputBlock();

void SetInputBlocked(bool blocked);

// The same for Windows.Gaming.Input controllers (what Forza Motorsport
// reads): called with every activation factory the game obtains, it wraps
// the game's controller lists and their GetCurrentReading (vtable hooks).
void OnGameActivationFactory(const wchar_t* runtimeClass, IUnknown* factory);
void SetGamepadBlocked(bool blocked);
// Asks the game's controller statics for their lists, so controllers the
// game learned of through events get their readings wrapped too.
void RefreshGamepadHooks();

// Called for every GetProcAddress the game's executable makes (through its
// import table, redirected at start-up). Logs controller-related lookups,
// wraps RoGetActivationFactory (to reach the game's controller factories)
// and XInputGetState / XInputGetStateEx. Otherwise returns `real`.
FARPROC OnGameGetProcAddress(HMODULE module, const char* name, FARPROC real);

// While one of these is alive on a thread, that thread's XInputGetState calls
// see the real controller state.
struct InputBlockBypass {
    InputBlockBypass();
    ~InputBlockBypass();
};

}  // namespace fmvr::hooks12
