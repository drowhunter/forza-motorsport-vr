#pragma once

#include <windows.h>

namespace fmvr {

// Returns the executable's import-address-table slot, or null if absent.
void** FindImportSlot(HMODULE module, const char* dll, const char* function);

template <typename Fn>
Fn* FindImport(HMODULE module, const char* dll, const char* function) {
    return reinterpret_cast<Fn*>(FindImportSlot(module, dll, function));
}

template <typename Fn>
bool WriteImport(Fn* slot, Fn value) {
    if (!slot) return false;
    DWORD previous = 0;
    if (!::VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &previous)) return false;
    ::InterlockedExchangePointer(reinterpret_cast<void* volatile*>(slot),
                                 reinterpret_cast<void*>(value));
    DWORD ignored = 0;
    ::VirtualProtect(slot, sizeof(*slot), previous, &ignored);
    return true;
}

}  // namespace fmvr
