#include "common/input_block.h"

#include <windows.h>

#include <xinput.h>

#include <atomic>
#include <cstring>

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

}  // namespace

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
