#include "common/input_block.h"

#include <windows.h>

#include <xinput.h>

#include <atomic>
#include <cstring>
#include <cwchar>
#include <cwctype>

#include "common/util/log.h"

namespace fmvr::hooks12 {
namespace {

using PFN_XInputGetState = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);

// XInputGetStateEx (ordinal 100): the same call plus the Guide button. Not
// patched, so it serves as "the original" for the patched XInputGetState.
PFN_XInputGetState g_getStateEx = nullptr;
std::atomic<bool> g_blocked{false};
thread_local int t_bypass = 0;

DWORD WINAPI XInputGetStateDetour(DWORD index, XINPUT_STATE* state) {
    const DWORD result = g_getStateEx(index, state);
    if (result == ERROR_SUCCESS && state != nullptr) {
        state->Gamepad.wButtons &= static_cast<WORD>(~0x0400);  // Guide: not part of XInputGetState
        if (t_bypass == 0 && g_blocked.load(std::memory_order_relaxed)) {
            // Still connected, nothing pressed, sticks and triggers at rest.
            std::memset(&state->Gamepad, 0, sizeof(state->Gamepad));
        }
    }
    return result;
}

// Wrappers handed to the game for its own XInput lookups.
PFN_XInputGetState g_gameGetState = nullptr;
PFN_XInputGetState g_gameGetStateEx = nullptr;
std::atomic<bool> g_gameCalledXInput{false};

DWORD BlockedState(DWORD result, XINPUT_STATE* state) {
    if (!g_gameCalledXInput.exchange(true)) {
        GVR_INFO("input block: the game reads XInput");
    }
    if (result == ERROR_SUCCESS && state != nullptr && g_blocked.load(std::memory_order_relaxed)) {
        std::memset(&state->Gamepad, 0, sizeof(state->Gamepad));
    }
    return result;
}

DWORD WINAPI GameGetStateDetour(DWORD index, XINPUT_STATE* state) {
    return BlockedState(g_gameGetState(index, state), state);
}

DWORD WINAPI GameGetStateExDetour(DWORD index, XINPUT_STATE* state) {
    return BlockedState(g_gameGetStateEx(index, state), state);
}

bool ModuleNameContains(HMODULE module, const wchar_t* fragment) {
    wchar_t path[MAX_PATH] = {};
    const DWORD length = ::GetModuleFileNameW(module, path, MAX_PATH);
    if (length == 0 || length == MAX_PATH) return false;
    for (wchar_t* c = path; *c; ++c) *c = static_cast<wchar_t>(::towlower(*c));
    return std::wcsstr(path, fragment) != nullptr;
}

// RoGetActivationFactory as the game calls it: logs which runtime classes
// it activates (bounded).
using PFN_RoGetActivationFactory = HRESULT(WINAPI*)(void* classId, REFIID iid, void** factory);
PFN_RoGetActivationFactory g_roGetActivationFactory = nullptr;

HRESULT WINAPI RoGetActivationFactoryDetour(void* classId, REFIID iid, void** factory) {
    static std::atomic<int> logged{0};
    using PFN_RawBuffer = const wchar_t*(WINAPI*)(void*, UINT32*);
    static const auto rawBuffer = reinterpret_cast<PFN_RawBuffer>(::GetProcAddress(
        ::GetModuleHandleW(L"combase.dll"), "WindowsGetStringRawBuffer"));
    if (rawBuffer != nullptr && fmvr::log::CountCall(logged) < 40) {
        UINT32 length = 0;
        const wchar_t* text = rawBuffer(classId, &length);
        GVR_INFO("game activates %ls", text != nullptr ? text : L"?");
    }
    const HRESULT result = g_roGetActivationFactory(classId, iid, factory);
    if (SUCCEEDED(result) && rawBuffer != nullptr && factory != nullptr && *factory != nullptr) {
        UINT32 length = 0;
        OnGameActivationFactory(rawBuffer(classId, &length), static_cast<IUnknown*>(*factory));
    }
    return result;
}

bool Interesting(const char* name) {
    static const char* const kFragments[] = {"XInput", "DirectInput", "GameInput", "RoGet",
                                             "RoActivate", "RawInput", "Hid"};
    for (const char* fragment : kFragments) {
        if (std::strstr(name, fragment) != nullptr) return true;
    }
    return false;
}

}  // namespace

FARPROC OnGameGetProcAddress(HMODULE module, const char* name, FARPROC real) {
    static std::atomic<int> logged{0};
    const bool xinput = ModuleNameContains(module, L"xinput");
    if (IS_INTRESOURCE(name)) {
        if (!xinput) return real;
        const auto ordinal = static_cast<unsigned>(reinterpret_cast<uintptr_t>(name));
        if (fmvr::log::CountCall(logged) < 60) GVR_INFO("game looks up XInput ordinal %u", ordinal);
        if (ordinal == 100) {
            g_gameGetStateEx = reinterpret_cast<PFN_XInputGetState>(real);
            return reinterpret_cast<FARPROC>(&GameGetStateExDetour);
        }
        return real;
    }
    if (Interesting(name) && fmvr::log::CountCall(logged) < 60) {
        GVR_INFO("game looks up %s", name);
    }
    if (std::strcmp(name, "RoGetActivationFactory") == 0) {
        g_roGetActivationFactory = reinterpret_cast<PFN_RoGetActivationFactory>(real);
        return reinterpret_cast<FARPROC>(&RoGetActivationFactoryDetour);
    }
    if (xinput && std::strcmp(name, "XInputGetState") == 0) {
        g_gameGetState = reinterpret_cast<PFN_XInputGetState>(real);
        return reinterpret_cast<FARPROC>(&GameGetStateDetour);
    }
    return real;
}

bool InstallInputBlock() {
    if (g_getStateEx != nullptr) {
        return true;
    }
    const HMODULE xinput = ::GetModuleHandleW(L"xinput1_4.dll");
    if (xinput == nullptr) {
        GVR_WARN("input block: xinput1_4.dll is not loaded; controller input cannot be blocked");
        return false;
    }
    auto* getState = reinterpret_cast<uint8_t*>(::GetProcAddress(xinput, "XInputGetState"));
    const auto getStateEx =
        reinterpret_cast<PFN_XInputGetState>(::GetProcAddress(xinput, MAKEINTRESOURCEA(100)));
    if (getState == nullptr || getStateEx == nullptr) {
        GVR_WARN("input block: XInput entry points not found; controller input cannot be blocked");
        return false;
    }

    // mov rax, imm64 ; jmp rax over the start of XInputGetState. Nothing of
    // the original has to be preserved: the wrapper never calls it.
    uint8_t patch[12] = {0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0};
    const auto target = reinterpret_cast<uint64_t>(&XInputGetStateDetour);
    std::memcpy(&patch[2], &target, sizeof(target));

    DWORD previous = 0;
    if (!::VirtualProtect(getState, sizeof(patch), PAGE_EXECUTE_READWRITE, &previous)) {
        return false;
    }
    g_getStateEx = getStateEx;  // before the patch can be reached
    std::memcpy(getState, patch, sizeof(patch));
    ::VirtualProtect(getState, sizeof(patch), previous, &previous);
    ::FlushInstructionCache(::GetCurrentProcess(), getState, sizeof(patch));
    GVR_INFO("input block: XInputGetState is wrapped");
    return true;
}

void SetInputBlocked(bool blocked) {
    g_blocked.store(blocked, std::memory_order_relaxed);
}

InputBlockBypass::InputBlockBypass() {
    ++t_bypass;
}

InputBlockBypass::~InputBlockBypass() {
    --t_bypass;
}

}  // namespace fmvr::hooks12
