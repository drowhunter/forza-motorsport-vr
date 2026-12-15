// Controller blocking for Windows.Gaming.Input, which is how Forza Motorsport
// reads controllers (it activates RawGameController, Gamepad and
// RacingWheel through RoGetActivationFactory; docs/ENGINE-NOTES.md, Input).
//
// A vtable hook on a Gamepad object the mod created on its own thread was
// never called by the game, so the hooks are placed on the game's own
// objects instead: the statics factories the game activates (handed to
// OnGameActivationFactory) get their controller-list getters wrapped, and
// every controller they return gets its GetCurrentReading slot swapped (one
// hook per distinct vtable; no code is modified). While blocking is on, the
// readings say nothing is pressed.

#include "common/input_block.h"

#include <windows.h>

#include <roapi.h>
#include <windows.gaming.input.h>
#include <wrl/client.h>

#include <atomic>
#include <cstring>
#include <cwchar>
#include <mutex>

#include "common/util/log.h"
#include "common/vtable_hook.h"

namespace fmvr::hooks12 {
namespace {

namespace wgi = ABI::Windows::Gaming::Input;
namespace collections = ABI::Windows::Foundation::Collections;
using Microsoft::WRL::ComPtr;

std::atomic<bool> g_blockedWgi{false};
std::mutex g_hookMutex;

// --- Per-vtable reading hooks ------------------------------------------------

constexpr size_t kMaxTables = 8;

struct TableHook {
    void** vtable = nullptr;
    VTableHook hook;
};

// The original for an object's vtable (null if not hooked).
template <size_t N>
void* OriginalFor(TableHook (&hooks)[N], void* self) {
    void** vtable = *static_cast<void***>(self);
    for (TableHook& entry : hooks) {
        if (entry.vtable == vtable) return entry.hook.Original<void*>();
    }
    return nullptr;
}

template <size_t N>
void HookTable(TableHook (&hooks)[N], void* object, size_t slot, void* detour, const char* what) {
    std::lock_guard<std::mutex> lock(g_hookMutex);
    void** vtable = *static_cast<void***>(object);
    for (TableHook& entry : hooks) {
        if (entry.vtable == vtable) return;
    }
    for (TableHook& entry : hooks) {
        if (entry.vtable == nullptr) {
            if (entry.hook.Install(object, slot, detour)) {
                entry.vtable = vtable;
                GVR_INFO("gamepad block: %s readings wrapped (vtable %p)", what, vtable);
            }
            return;
        }
    }
}

// IGamepad: IInspectable (6), get_Vibration, put_Vibration, GetCurrentReading.
constexpr size_t kGamepadReadingSlot = 8;
// IRawGameController: IInspectable (6), get_AxisCount, get_ButtonCount,
// get_ForceFeedbackMotors, get_HardwareProductId, get_HardwareVendorId,
// get_SwitchCount, GetButtonLabel, GetCurrentReading (13).
constexpr size_t kRawReadingSlot = 13;
// IRacingWheel: IInspectable (6), get_HasClutch, get_HasHandbrake,
// get_HasPatternShifter, get_MaxPatternShifterGear, get_MaxWheelAngle,
// get_WheelMotor, GetButtonLabel, GetCurrentReading (13).
constexpr size_t kWheelReadingSlot = 13;

TableHook g_gamepadHooks[kMaxTables];
TableHook g_rawHooks[kMaxTables];
TableHook g_wheelHooks[kMaxTables];
std::atomic<bool> g_gamepadCalled{false};
std::atomic<bool> g_rawCalled{false};
std::atomic<bool> g_wheelCalled{false};

using PFN_GamepadReading = HRESULT(STDMETHODCALLTYPE*)(wgi::IGamepad*, wgi::GamepadReading*);
using PFN_RawReading = HRESULT(STDMETHODCALLTYPE*)(wgi::IRawGameController*, UINT32, boolean*,
                                                   UINT32, wgi::GameControllerSwitchPosition*,
                                                   UINT32, DOUBLE*, UINT64*);
using PFN_WheelReading = HRESULT(STDMETHODCALLTYPE*)(wgi::IRacingWheel*,
                                                     wgi::RacingWheelReading*);

HRESULT STDMETHODCALLTYPE GamepadReadingDetour(wgi::IGamepad* self,
                                               wgi::GamepadReading* reading) {
    const auto original = reinterpret_cast<PFN_GamepadReading>(OriginalFor(g_gamepadHooks, self));
    if (original == nullptr) return E_FAIL;
    if (!g_gamepadCalled.exchange(true)) GVR_INFO("gamepad block: the game reads Gamepad");
    const HRESULT result = original(self, reading);
    if (SUCCEEDED(result) && reading != nullptr && g_blockedWgi.load(std::memory_order_relaxed)) {
        wgi::GamepadReading rest{};
        rest.Timestamp = reading->Timestamp;
        *reading = rest;
    }
    return result;
}

// Axes are held where they were when blocking began (a stick's rest is 0.5,
// a trigger's 0, and which axis is which is not known); buttons released,
// switches centred.
constexpr UINT32 kMaxAxes = 16;
thread_local double t_heldAxes[kMaxAxes] = {};
thread_local bool t_holding = false;

HRESULT STDMETHODCALLTYPE RawReadingDetour(wgi::IRawGameController* self, UINT32 buttonCount,
                                           boolean* buttons, UINT32 switchCount,
                                           wgi::GameControllerSwitchPosition* switches,
                                           UINT32 axisCount, DOUBLE* axes, UINT64* timestamp) {
    const auto original = reinterpret_cast<PFN_RawReading>(OriginalFor(g_rawHooks, self));
    if (original == nullptr) return E_FAIL;
    if (!g_rawCalled.exchange(true)) {
        GVR_INFO("gamepad block: the game reads RawGameController (%u buttons, %u switches, "
                 "%u axes)", buttonCount, switchCount, axisCount);
    }
    const HRESULT result =
        original(self, buttonCount, buttons, switchCount, switches, axisCount, axes, timestamp);
    if (FAILED(result)) return result;
    if (!g_blockedWgi.load(std::memory_order_relaxed)) {
        t_holding = false;
        return result;
    }
    if (!t_holding) {
        t_holding = true;
        for (UINT32 i = 0; i < axisCount && i < kMaxAxes && axes != nullptr; ++i) {
            t_heldAxes[i] = axes[i];
        }
    }
    for (UINT32 i = 0; i < buttonCount && buttons != nullptr; ++i) buttons[i] = false;
    for (UINT32 i = 0; i < switchCount && switches != nullptr; ++i) {
        switches[i] = wgi::GameControllerSwitchPosition_Center;
    }
    for (UINT32 i = 0; i < axisCount && i < kMaxAxes && axes != nullptr; ++i) {
        axes[i] = t_heldAxes[i];
    }
    return result;
}

HRESULT STDMETHODCALLTYPE WheelReadingDetour(wgi::IRacingWheel* self,
                                             wgi::RacingWheelReading* reading) {
    const auto original = reinterpret_cast<PFN_WheelReading>(OriginalFor(g_wheelHooks, self));
    if (original == nullptr) return E_FAIL;
    if (!g_wheelCalled.exchange(true)) GVR_INFO("gamepad block: the game reads RacingWheel");
    const HRESULT result = original(self, reading);
    if (SUCCEEDED(result) && reading != nullptr && g_blockedWgi.load(std::memory_order_relaxed)) {
        // Buttons released and pedals up; the wheel angle stays where it is
        // (it cannot be centred without fighting the driver's hands).
        reading->Buttons = wgi::RacingWheelButtons_None;
        reading->Throttle = reading->Brake = reading->Clutch = reading->Handbrake = 0.0;
    }
    return result;
}

void HookGamepad(wgi::IGamepad* pad) {
    HookTable(g_gamepadHooks, pad, kGamepadReadingSlot,
              reinterpret_cast<void*>(&GamepadReadingDetour), "Gamepad");
}
void HookRaw(wgi::IRawGameController* raw) {
    HookTable(g_rawHooks, raw, kRawReadingSlot, reinterpret_cast<void*>(&RawReadingDetour),
              "RawGameController");
}
void HookWheel(wgi::IRacingWheel* wheel) {
    HookTable(g_wheelHooks, wheel, kWheelReadingSlot, reinterpret_cast<void*>(&WheelReadingDetour),
              "RacingWheel");
}

// --- Statics: the controller lists the game asks for ---------------------------

// IGamepadStatics / IRawGameControllerStatics / IRacingWheelStatics:
// IInspectable (6), add_Added, remove_Added, add_Removed, remove_Removed,
// get_<list> (10).
constexpr size_t kListSlot = 10;

template <typename T>
using PFN_List = HRESULT(STDMETHODCALLTYPE*)(void*, collections::IVectorView<T*>**);

VTableHook g_gamepadList;
VTableHook g_rawList;
VTableHook g_wheelList;
// The game's statics, kept so the mod can ask for the controller lists
// itself: the game learns of controllers through the Added events and does
// not always ask for the lists, so their readings would stay unwrapped.
ComPtr<IUnknown> g_gamepadStatics;
ComPtr<IUnknown> g_rawStatics;
ComPtr<IUnknown> g_wheelStatics;

template <typename Interface, typename Runtime>
void HookEach(collections::IVectorView<Runtime*>* list, void (*hook)(Interface*)) {
    unsigned count = 0;
    if (list == nullptr || FAILED(list->get_Size(&count))) return;
    for (unsigned i = 0; i < count; ++i) {
        ComPtr<Interface> item;
        if (SUCCEEDED(list->GetAt(i, &item)) && item != nullptr) hook(item.Get());
    }
}

HRESULT STDMETHODCALLTYPE GamepadListDetour(void* self,
                                            collections::IVectorView<wgi::Gamepad*>** out) {
    const HRESULT result = g_gamepadList.Original<PFN_List<wgi::Gamepad>>()(self, out);
    if (SUCCEEDED(result) && out != nullptr) HookEach<wgi::IGamepad>(*out, &HookGamepad);
    return result;
}

HRESULT STDMETHODCALLTYPE RawListDetour(
    void* self, collections::IVectorView<wgi::RawGameController*>** out) {
    const HRESULT result = g_rawList.Original<PFN_List<wgi::RawGameController>>()(self, out);
    if (SUCCEEDED(result) && out != nullptr) HookEach<wgi::IRawGameController>(*out, &HookRaw);
    return result;
}

HRESULT STDMETHODCALLTYPE WheelListDetour(void* self,
                                          collections::IVectorView<wgi::RacingWheel*>** out) {
    const HRESULT result = g_wheelList.Original<PFN_List<wgi::RacingWheel>>()(self, out);
    if (SUCCEEDED(result) && out != nullptr) HookEach<wgi::IRacingWheel>(*out, &HookWheel);
    return result;
}

template <typename Statics>
void HookList(IUnknown* factory, VTableHook* hook, void* detour, const char* what,
              ComPtr<IUnknown>* keep) {
    std::lock_guard<std::mutex> lock(g_hookMutex);
    if (hook->installed()) return;
    ComPtr<Statics> statics;
    if (FAILED(factory->QueryInterface(IID_PPV_ARGS(&statics)))) {
        GVR_WARN("gamepad block: the game's %s factory has no statics interface", what);
        return;
    }
    statics.As(keep);
    if (hook->Install(statics.Get(), kListSlot, detour)) {
        GVR_INFO("gamepad block: watching the game's %s list", what);
    }
}

}  // namespace

void OnGameActivationFactory(const wchar_t* runtimeClass, IUnknown* factory) {
    if (runtimeClass == nullptr || factory == nullptr) return;
    if (std::wcscmp(runtimeClass, RuntimeClass_Windows_Gaming_Input_Gamepad) == 0) {
        HookList<wgi::IGamepadStatics>(factory, &g_gamepadList,
                                       reinterpret_cast<void*>(&GamepadListDetour), "Gamepad",
                                       &g_gamepadStatics);
    } else if (std::wcscmp(runtimeClass, RuntimeClass_Windows_Gaming_Input_RawGameController) ==
               0) {
        HookList<wgi::IRawGameControllerStatics>(
            factory, &g_rawList, reinterpret_cast<void*>(&RawListDetour), "RawGameController",
            &g_rawStatics);
    } else if (std::wcscmp(runtimeClass, RuntimeClass_Windows_Gaming_Input_RacingWheel) == 0) {
        HookList<wgi::IRacingWheelStatics>(factory, &g_wheelList,
                                           reinterpret_cast<void*>(&WheelListDetour),
                                           "RacingWheel", &g_wheelStatics);
    }
}

void RefreshGamepadHooks() {
    // Through the list getters, so the detours above hook what they return.
    ComPtr<IUnknown> padStatics, rawStatics, wheelStatics;
    {
        std::lock_guard<std::mutex> lock(g_hookMutex);
        padStatics = g_gamepadStatics;
        rawStatics = g_rawStatics;
        wheelStatics = g_wheelStatics;
    }
    ComPtr<wgi::IGamepadStatics> pads;
    if (padStatics != nullptr && SUCCEEDED(padStatics.As(&pads))) {
        ComPtr<collections::IVectorView<wgi::Gamepad*>> list;
        pads->get_Gamepads(&list);
    }
    ComPtr<wgi::IRawGameControllerStatics> raws;
    if (rawStatics != nullptr && SUCCEEDED(rawStatics.As(&raws))) {
        ComPtr<collections::IVectorView<wgi::RawGameController*>> list;
        raws->get_RawGameControllers(&list);
    }
    ComPtr<wgi::IRacingWheelStatics> wheels;
    if (wheelStatics != nullptr && SUCCEEDED(wheelStatics.As(&wheels))) {
        ComPtr<collections::IVectorView<wgi::RacingWheel*>> list;
        wheels->get_RacingWheels(&list);
    }
}

void SetGamepadBlocked(bool blocked) {
    g_blockedWgi.store(blocked, std::memory_order_relaxed);
}

}  // namespace fmvr::hooks12
