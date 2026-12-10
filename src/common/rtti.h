#pragma once

#include <windows.h>

#include <cstdint>
#include <vector>

namespace fmvr::rtti {

// One virtual-function table of a polymorphic class, located through the
// MSVC x64 RTTI the module carries (TypeDescriptor -> CompleteObjectLocator
// -> the table whose slot -1 points at that locator). Read-only: nothing in
// the game is written or called.
struct VTable {
    const void* const* table = nullptr;  // slot 0
    uint32_t objectOffset = 0;           // where this table's pointer sits in the object
    uint32_t tableRva = 0;               // table - module base
};

// Every table of every class whose decorated RTTI name (".?AV<name>@@" or
// ".?AU<name>@@", namespaces included) contains `nameFragment`. `names`, if
// given, receives the full decorated name of each result.
std::vector<VTable> FindVTables(HMODULE module, const char* nameFragment,
                                std::vector<const char*>* names = nullptr);

// The class name of a live object, from its first table pointer, or null if
// `object` does not look like a polymorphic object of `module`. Guarded
// against unreadable memory.
const char* ClassNameOf(HMODULE module, const void* object);

}  // namespace fmvr::rtti
