#include "common/rtti.h"

#include <algorithm>
#include <cstring>

namespace fmvr::rtti {
namespace {

struct Section {
    const unsigned char* begin = nullptr;
    size_t size = 0;
};

struct Image {
    const unsigned char* base = nullptr;
    Section data;   // .data: type descriptors
    Section rdata;  // .rdata: locators and tables
    uint64_t preferredBase = 0;  // ImageBase from the header
    bool ok = false;
};

Image Parse(HMODULE module) {
    Image image;
    image.base = reinterpret_cast<const unsigned char*>(module);
    if (image.base == nullptr) return image;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image.base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return image;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(image.base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return image;
    image.preferredBase = nt->OptionalHeader.ImageBase;
    const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section) {
        char name[9] = {};
        std::memcpy(name, section->Name, 8);
        const Section span{image.base + section->VirtualAddress, section->Misc.VirtualSize};
        if (std::strcmp(name, ".data") == 0) image.data = span;
        if (std::strcmp(name, ".rdata") == 0) image.rdata = span;
    }
    image.ok = image.data.begin != nullptr && image.rdata.begin != nullptr;
    return image;
}

bool Contains(const Section& section, const void* address, size_t size) {
    // Integer arithmetic: a near-null pointer minus a few bytes must not wrap
    // around into range.
    const auto p = reinterpret_cast<uintptr_t>(address);
    const auto begin = reinterpret_cast<uintptr_t>(section.begin);
    return p >= begin && size <= section.size && p - begin <= section.size - size;
}

// x64 CompleteObjectLocator.
struct Locator {
    uint32_t signature;  // 1 on x64
    uint32_t offset;
    uint32_t cdOffset;
    uint32_t typeDescriptor;  // RVA
    uint32_t classDescriptor; // RVA
    uint32_t self;            // RVA of this locator
};

}  // namespace

std::vector<VTable> FindVTables(HMODULE module, const char* nameFragment,
                                std::vector<const char*>* names) {
    std::vector<VTable> result;
    const Image image = Parse(module);
    if (!image.ok || nameFragment == nullptr || *nameFragment == '\0') return result;
    const uintptr_t base = reinterpret_cast<uintptr_t>(image.base);

    // Type descriptors: { vftable*, spare*, char name[] } with name ".?A...".
    std::vector<std::pair<uint32_t, const char*>> descriptors;
    const size_t fragment = std::strlen(nameFragment);
    for (size_t i = 16; i + 4 < image.data.size; ++i) {
        const char* name = reinterpret_cast<const char*>(image.data.begin + i);
        if (name[0] != '.' || name[1] != '?' || name[2] != 'A') continue;
        const size_t length = strnlen(name, image.data.size - i);
        if (length >= image.data.size - i || length < 6) continue;
        if (std::search(name, name + length, nameFragment, nameFragment + fragment) ==
            name + length) {
            i += length;
            continue;
        }
        const uint32_t rva = static_cast<uint32_t>(image.data.begin + i - 16 - image.base);
        descriptors.emplace_back(rva, name);
        i += length;
    }
    if (descriptors.empty()) return result;

    // Locators that name one of them, then the tables that point at those.
    const auto* rdata = image.rdata.begin;
    for (size_t i = 0; i + sizeof(Locator) <= image.rdata.size; i += 4) {
        const auto* locator = reinterpret_cast<const Locator*>(rdata + i);
        if (locator->signature != 1 ||
            locator->self != static_cast<uint32_t>(rdata + i - image.base)) {
            continue;
        }
        const char* name = nullptr;
        for (const auto& [rva, descriptorName] : descriptors) {
            if (locator->typeDescriptor == rva) name = descriptorName;
        }
        if (name == nullptr) continue;
        const uint64_t locatorAddress = reinterpret_cast<uint64_t>(locator);
        // An image mapped without relocation (the offline census tool) still
        // holds pointers based at the preferred ImageBase.
        const uint64_t unrelocated = image.preferredBase + locator->self;
        for (size_t j = 0; j + 16 <= image.rdata.size; j += 8) {
            uint64_t value = 0;
            std::memcpy(&value, rdata + j, sizeof(value));
            if (value != locatorAddress && value != unrelocated) continue;
            VTable table;
            table.table = reinterpret_cast<const void* const*>(rdata + j + 8);
            table.objectOffset = locator->offset;
            table.tableRva = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(table.table) - base);
            result.push_back(table);
            if (names != nullptr) names->push_back(name);
        }
    }
    return result;
}

namespace {

// Whether [address, address + size) is committed, readable memory.
bool Readable(const void* address, size_t size) {
    const auto* p = static_cast<const unsigned char*>(address);
    while (size != 0) {
        MEMORY_BASIC_INFORMATION info{};
        if (::VirtualQuery(p, &info, sizeof(info)) == 0 || info.State != MEM_COMMIT ||
            (info.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0 || info.Protect == 0) {
            return false;
        }
        const auto* end = static_cast<const unsigned char*>(info.BaseAddress) + info.RegionSize;
        const size_t here = static_cast<size_t>(end - p);
        if (here >= size) return true;
        size -= here;
        p = end;
    }
    return true;
}

bool ReadPointer(const void* address, const void** out) {
    if (!Readable(address, sizeof(void*))) return false;
    std::memcpy(out, address, sizeof(void*));
    return true;
}

}  // namespace

const char* ClassNameOf(HMODULE module, const void* object) {
    const Image image = Parse(module);
    const void* table = nullptr;
    if (!image.ok || object == nullptr || !ReadPointer(object, &table) ||
        reinterpret_cast<uintptr_t>(table) < 8 ||
        !Contains(image.rdata, static_cast<const unsigned char*>(table) - 8, 8)) {
        return nullptr;
    }
    const void* locatorPointer = nullptr;
    std::memcpy(&locatorPointer, static_cast<const unsigned char*>(table) - 8, 8);
    if (!Contains(image.rdata, locatorPointer, sizeof(Locator))) return nullptr;
    const auto* locator = static_cast<const Locator*>(locatorPointer);
    if (locator->signature != 1) return nullptr;
    const unsigned char* descriptor = image.base + locator->typeDescriptor;
    if (!Contains(image.data, descriptor, 20)) return nullptr;
    return reinterpret_cast<const char*>(descriptor + 16);
}

}  // namespace fmvr::rtti
