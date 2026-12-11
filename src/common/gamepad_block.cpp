// Controller blocking for games that read the pad through
// Windows.Gaming.Input (Forza Motorsport does; it never loads XInput).
//
// The Gamepad runtime class's IGamepad vtable lives in
// Windows.Gaming.Input.dll and is shared by every Gamepad object, so swapping
// its GetCurrentReading entry (a vtable patch, no code is modified) changes
// what the game reads. The mod's own reads go through XInput and are not
// affected.

#include "common/input_block.h"

#include <windows.h>

#include <roapi.h>
#include <windows.gaming.input.h>
#include <wrl/client.h>
#include <wrl/wrappers/corewrappers.h>

#include <atomic>

#include "common/util/log.h"
#include "common/vtable_hook.h"

namespace fmvr::hooks12 {
namespace {

namespace wgi = ABI::Windows::Gaming::Input;
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Wrappers::HStringReference;

// IUnknown (3) + IInspectable (3), then get_Vibration, put_Vibration,
// GetCurrentReading (windows.gaming.input.h, IGamepad).
constexpr size_t kGetCurrentReadingSlot = 8;

using PFN_GetCurrentReading = HRESULT(STDMETHODCALLTYPE*)(wgi::IGamepad*, wgi::GamepadReading*);

VTableHook g_readingHook;
std::atomic<bool> g_blockedWgi{false};

HRESULT STDMETHODCALLTYPE GetCurrentReadingDetour(wgi::IGamepad* self,
                                                  wgi::GamepadReading* reading) {
    const HRESULT result =
        g_readingHook.Original<PFN_GetCurrentReading>()(self, reading);
    if (SUCCEEDED(result) && reading != nullptr && g_blockedWgi.load(std::memory_order_relaxed)) {
        static std::atomic<bool> logged{false};
        if (reading->Buttons != wgi::GamepadButtons_None && !logged.exchange(true)) {
            GVR_INFO("gamepad block: hid buttons 0x%X from the game", static_cast<unsigned>(reading->Buttons));
        }
        // Keep the timestamp; nothing pressed, sticks and triggers at rest.
        reading->Buttons = wgi::GamepadButtons_None;
        reading->LeftTrigger = reading->RightTrigger = 0.0;
        reading->LeftThumbstickX = reading->LeftThumbstickY = 0.0;
        reading->RightThumbstickX = reading->RightThumbstickY = 0.0;
    }
    return result;
}

// Hooks the vtable through the first connected gamepad. False while there is
// none (Windows enumerates pads a moment after the first query).
bool TryHook(wgi::IGamepadStatics* statics) {
    ComPtr<ABI::Windows::Foundation::Collections::IVectorView<wgi::Gamepad*>> pads;
    unsigned count = 0;
    if (FAILED(statics->get_Gamepads(&pads)) || FAILED(pads->get_Size(&count)) || count == 0) {
        return false;
    }
    ComPtr<wgi::IGamepad> pad;
    if (FAILED(pads->GetAt(0, &pad)) || pad == nullptr) {
        return false;
    }
    return g_readingHook.Install(pad.Get(), kGetCurrentReadingSlot,
                                 reinterpret_cast<void*>(&GetCurrentReadingDetour));
}

DWORD WINAPI HookThread(LPVOID) {
    const HRESULT init = ::RoInitialize(RO_INIT_MULTITHREADED);
    ComPtr<wgi::IGamepadStatics> statics;
    const HRESULT got = ::RoGetActivationFactory(
        HStringReference(RuntimeClass_Windows_Gaming_Input_Gamepad).Get(),
        IID_PPV_ARGS(&statics));
    if (FAILED(got)) {
        GVR_WARN("gamepad block: Windows.Gaming.Input unavailable (0x%08lX)",
                 static_cast<unsigned long>(got));
    } else {
        // Polled: a pad may be plugged in at any time.
        bool waiting = false;
        while (!TryHook(statics.Get())) {
            if (!waiting) {
                GVR_INFO("gamepad block: waiting for a controller");
                waiting = true;
            }
            ::Sleep(1000);
        }
        GVR_INFO("gamepad block: Windows.Gaming.Input Gamepad readings wrapped");
    }
    statics.Reset();
    if (SUCCEEDED(init)) {
        ::RoUninitialize();
    }
    return 0;
}

}  // namespace

void InstallGamepadBlock() {
    static bool started = false;
    if (started) {
        return;
    }
    started = true;
    if (HANDLE thread = ::CreateThread(nullptr, 0, &HookThread, nullptr, 0, nullptr)) {
        ::CloseHandle(thread);
    }
}

void SetGamepadBlocked(bool blocked) {
    g_blockedWgi.store(blocked, std::memory_order_relaxed);
}

}  // namespace fmvr::hooks12
