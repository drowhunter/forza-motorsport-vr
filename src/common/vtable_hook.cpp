#include "common/vtable_hook.h"

#include <windows.h>

#include "common/util/log.h"

namespace fmvr {

VTableHook::~VTableHook() {
    Remove();
}

bool VTableHook::Install(void* comObject, size_t index, void* detour) {
    if (comObject == nullptr || detour == nullptr) {
        return false;
    }
    if (installed()) {
        GVR_WARN("vtable hook already installed at index %zu", index_);
        return false;
    }

    return InstallInTable(*reinterpret_cast<void***>(comObject), index, detour);
}

bool VTableHook::InstallInTable(void** vtable, size_t index, void* detour) {
    if (vtable == nullptr || detour == nullptr) {
        return false;
    }
    if (installed()) {
        GVR_WARN("vtable hook already installed at index %zu", index_);
        return false;
    }

    void** slot = &vtable[index];

    DWORD previousProtection = 0;
    if (!::VirtualProtect(slot, sizeof(void*), PAGE_READWRITE,
                          &previousProtection)) {
        GVR_ERROR("VirtualProtect failed for vtable slot %zu (error %lu)",
                  index, ::GetLastError());
        return false;
    }

    original_ = ::InterlockedExchangePointer(slot, detour);

    DWORD ignored = 0;
    ::VirtualProtect(slot, sizeof(void*), previousProtection, &ignored);
    ::FlushInstructionCache(::GetCurrentProcess(), nullptr, 0);

    vtable_ = vtable;
    index_ = index;
    detour_ = detour;

    GVR_INFO("hooked vtable[%zu]: %p -> %p", index, original_, detour);
    return true;
}

bool VTableHook::Reassert() {
    if (!installed()) {
        return false;
    }
    void** slot = &vtable_[index_];
    void* current = *reinterpret_cast<void* volatile*>(slot);
    if (current == detour_) {
        return false;
    }
    DWORD previousProtection = 0;
    if (!::VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &previousProtection)) {
        return false;
    }
    original_ = current;
    ::InterlockedExchangePointer(slot, detour_);
    DWORD ignored = 0;
    ::VirtualProtect(slot, sizeof(void*), previousProtection, &ignored);
    return true;
}

void VTableHook::Remove() {
    if (!installed()) {
        return;
    }

    void** slot = &vtable_[index_];

    DWORD previousProtection = 0;
    if (::VirtualProtect(slot, sizeof(void*), PAGE_READWRITE,
                         &previousProtection)) {
        ::InterlockedExchangePointer(slot, original_);
        DWORD ignored = 0;
        ::VirtualProtect(slot, sizeof(void*), previousProtection, &ignored);
        ::FlushInstructionCache(::GetCurrentProcess(), nullptr, 0);
    }

    vtable_ = nullptr;
    index_ = 0;
    original_ = nullptr;
}

}  // namespace fmvr
