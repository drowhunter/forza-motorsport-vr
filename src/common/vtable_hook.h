#pragma once

#include <cstddef>

namespace fmvr {

// Swaps a single entry in a COM object's vtable.
//
// This is deliberately not a trampoline hook: COM vtables are shared by every
// instance of an implementation, so patching the slot on any one object (even
// a throwaway one we created ourselves) redirects the calls made on the game's
// objects too. No code is modified, so nothing has to be disassembled and no
// instruction-length decoder is needed.
class VTableHook {
public:
    VTableHook() = default;
    ~VTableHook();

    VTableHook(const VTableHook&) = delete;
    VTableHook& operator=(const VTableHook&) = delete;

    bool Install(void* comObject, size_t index, void* detour);
    // The same for a table found without an object (e.g. through RTTI).
    bool InstallInTable(void** vtable, size_t index, void* detour);
    void Remove();
    // Puts the detour back if something replaced the slot since (a driver
    // can rewrite an immediate context's table); the replacement becomes the
    // original. True if the slot had to be restored.
    bool Reassert();

    bool installed() const { return vtable_ != nullptr; }

    template <typename Fn>
    Fn Original() const {
        return reinterpret_cast<Fn>(original_);
    }

private:
    void** vtable_ = nullptr;
    size_t index_ = 0;
    void* original_ = nullptr;
    void* detour_ = nullptr;
};

}  // namespace fmvr
