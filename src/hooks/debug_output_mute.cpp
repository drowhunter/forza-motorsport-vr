// The game's own OutputDebugString calls, made silent (import-table
// redirect, no code modified). Each call waits up to 10 s when a program on
// the PC holds the debug-output buffer without reading it; on the user's PC
// that made the game take minutes to start and stop responding
// (docs/ENGINE-NOTES.md, Game settings). Under a debugger they pass through.

#include "hooks/debug_output_mute.h"

#include <windows.h>

#include "common/import_hook.h"
#include "common/util/log.h"

namespace fmvr::hooks12 {
namespace {

using PFN_OutputDebugStringA = void(WINAPI*)(LPCSTR);
using PFN_OutputDebugStringW = void(WINAPI*)(LPCWSTR);
PFN_OutputDebugStringA g_outputA = nullptr;
PFN_OutputDebugStringW g_outputW = nullptr;

void WINAPI OutputDebugStringADetour(LPCSTR text) {
    if (::IsDebuggerPresent()) g_outputA(text);
}

void WINAPI OutputDebugStringWDetour(LPCWSTR text) {
    if (::IsDebuggerPresent()) g_outputW(text);
}

template <typename Fn>
bool Redirect(const char* name, Fn* original, Fn detour) {
    void** slot = FindImportSlot(::GetModuleHandleW(nullptr), "KERNEL32.dll", name);
    if (slot == nullptr) return false;
    *original = reinterpret_cast<Fn>(*slot);
    return WriteImport(slot, reinterpret_cast<void*>(detour));
}

}  // namespace

void MuteGameDebugOutput() {
    const bool a = Redirect("OutputDebugStringA", &g_outputA, &OutputDebugStringADetour);
    const bool w = Redirect("OutputDebugStringW", &g_outputW, &OutputDebugStringWDetour);
    GVR_INFO("debug output: the game's OutputDebugString %s", a && w ? "muted" : "NOT muted");
}

}  // namespace fmvr::hooks12
