// Offline RTTI census: maps an executable as an image (no code runs) and
// prints the vtables of every class whose RTTI name contains a fragment.
//   rtti_census <exe> <fragment> [<fragment> ...]
// Uses the same code as the mod (src/common/rtti.cpp).
#include <windows.h>

#include <cstdio>
#include <vector>

#include "common/rtti.h"

int wmain(int argc, wchar_t** argv) {
    if (argc < 3) {
        std::fwprintf(stderr, L"usage: rtti_census <exe> <fragment>...\n");
        return 2;
    }
    const HMODULE mapped = ::LoadLibraryExW(argv[1], nullptr, LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (mapped == nullptr) {
        std::fwprintf(stderr, L"cannot map %ls (error %lu)\n", argv[1], ::GetLastError());
        return 1;
    }
    // Image-resource handles carry flag bits in the low two bits.
    const auto module = reinterpret_cast<HMODULE>(reinterpret_cast<uintptr_t>(mapped) & ~uintptr_t{3});
    for (int i = 2; i < argc; ++i) {
        char fragment[256] = {};
        ::WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, fragment, sizeof(fragment), nullptr, nullptr);
        std::vector<const char*> names;
        const auto tables = fmvr::rtti::FindVTables(module, fragment, &names);
        std::printf("%s: %zu table(s)\n", fragment, tables.size());
        for (size_t t = 0; t < tables.size(); ++t) {
            std::printf("  +0x%08X  offset 0x%-5X %s\n", tables[t].tableRva, tables[t].objectOffset,
                        names[t]);
        }
    }
    ::FreeLibrary(mapped);
    return 0;
}
