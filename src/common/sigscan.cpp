#include "common/sigscan.h"

#include <windows.h>
#include <winnt.h>

#include <cctype>
#include <cstring>

#include "common/util/log.h"

namespace fmvr::mem {
namespace {

bool HexValue(char c, uint8_t* out) {
    if (c >= '0' && c <= '9') { *out = static_cast<uint8_t>(c - '0'); return true; }
    if (c >= 'a' && c <= 'f') { *out = static_cast<uint8_t>(c - 'a' + 10); return true; }
    if (c >= 'A' && c <= 'F') { *out = static_cast<uint8_t>(c - 'A' + 10); return true; }
    return false;
}

bool RegionAllows(const void* address, size_t size, DWORD acceptedProtection) {
    MEMORY_BASIC_INFORMATION info = {};
    const uint8_t* cursor = static_cast<const uint8_t*>(address);
    const uint8_t* end = cursor + size;

    while (cursor < end) {
        if (::VirtualQuery(cursor, &info, sizeof(info)) == 0) {
            return false;
        }
        if (info.State != MEM_COMMIT) {
            return false;
        }
        if ((info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) {
            return false;
        }
        if ((info.Protect & acceptedProtection) == 0) {
            return false;
        }
        cursor = static_cast<const uint8_t*>(info.BaseAddress) + info.RegionSize;
    }
    return true;
}

}  // namespace

ModuleRange MainModule() {
    ModuleRange range;
    HMODULE module = ::GetModuleHandleW(nullptr);
    if (module == nullptr) {
        return range;
    }

    const auto* dosHeader = reinterpret_cast<const IMAGE_DOS_HEADER*>(module);
    if (dosHeader->e_magic != IMAGE_DOS_SIGNATURE) {
        return range;
    }
    const auto* ntHeaders = reinterpret_cast<const IMAGE_NT_HEADERS*>(
        reinterpret_cast<const uint8_t*>(module) + dosHeader->e_lfanew);
    if (ntHeaders->Signature != IMAGE_NT_SIGNATURE) {
        return range;
    }

    range.base = reinterpret_cast<uintptr_t>(module);
    range.size = ntHeaders->OptionalHeader.SizeOfImage;
    return range;
}

ModuleRange CodeSection(const ModuleRange& module) {
    ModuleRange range;
    if (!module.valid()) {
        return range;
    }

    const auto* dosHeader = reinterpret_cast<const IMAGE_DOS_HEADER*>(module.base);
    const auto* ntHeaders = reinterpret_cast<const IMAGE_NT_HEADERS*>(
        module.base + dosHeader->e_lfanew);
    const auto* section = IMAGE_FIRST_SECTION(ntHeaders);

    for (WORD i = 0; i < ntHeaders->FileHeader.NumberOfSections; ++i, ++section) {
        if ((section->Characteristics & IMAGE_SCN_CNT_CODE) != 0 ||
            std::memcmp(section->Name, ".text", 5) == 0) {
            range.base = module.base + section->VirtualAddress;
            range.size = section->Misc.VirtualSize;
            return range;
        }
    }

    // No code section found; fall back to the whole image rather than failing.
    return module;
}

bool ParsePattern(const std::string& text, Pattern* out) {
    if (out == nullptr) {
        return false;
    }
    out->bytes.clear();
    out->wildcard.clear();

    size_t index = 0;
    while (index < text.size()) {
        const char c = text[index];
        if (std::isspace(static_cast<unsigned char>(c))) {
            ++index;
            continue;
        }

        if (c == '?') {
            out->bytes.push_back(0);
            out->wildcard.push_back(true);
            ++index;
            if (index < text.size() && text[index] == '?') {
                ++index;  // the second '?' of "??"
            }
            continue;
        }

        uint8_t high = 0;
        uint8_t low = 0;
        if (index + 1 >= text.size() || !HexValue(text[index], &high) ||
            !HexValue(text[index + 1], &low)) {
            GVR_ERROR("bad byte in pattern at offset %zu: '%s'", index,
                      text.c_str());
            out->bytes.clear();
            out->wildcard.clear();
            return false;
        }
        out->bytes.push_back(static_cast<uint8_t>((high << 4) | low));
        out->wildcard.push_back(false);
        index += 2;
    }

    if (out->bytes.empty()) {
        return false;
    }

    // A pattern that starts with a wildcard cannot be anchored and scans far
    // slower for no benefit.
    if (out->wildcard.front()) {
        GVR_WARN("pattern starts with a wildcard -- consider anchoring it");
    }
    return true;
}

uintptr_t Scan(const Pattern& pattern, const ModuleRange& range) {
    if (pattern.empty() || !range.valid() || pattern.size() > range.size) {
        return 0;
    }

    const auto* data = reinterpret_cast<const uint8_t*>(range.base);
    const size_t last = range.size - pattern.size();
    const uint8_t firstByte = pattern.bytes[0];
    const bool firstIsWildcard = pattern.wildcard[0];

    for (size_t offset = 0; offset <= last; ++offset) {
        if (!firstIsWildcard && data[offset] != firstByte) {
            continue;
        }
        size_t i = 1;
        for (; i < pattern.size(); ++i) {
            if (!pattern.wildcard[i] && data[offset + i] != pattern.bytes[i]) {
                break;
            }
        }
        if (i == pattern.size()) {
            return range.base + offset;
        }
    }
    return 0;
}

size_t CountMatches(const Pattern& pattern, const ModuleRange& range,
                    size_t limit) {
    if (pattern.empty() || !range.valid() || pattern.size() > range.size) {
        return 0;
    }

    const auto* data = reinterpret_cast<const uint8_t*>(range.base);
    const size_t last = range.size - pattern.size();
    size_t matches = 0;

    for (size_t offset = 0; offset <= last && matches < limit; ++offset) {
        size_t i = 0;
        for (; i < pattern.size(); ++i) {
            if (!pattern.wildcard[i] && data[offset + i] != pattern.bytes[i]) {
                break;
            }
        }
        if (i == pattern.size()) {
            ++matches;
        }
    }
    return matches;
}

uintptr_t ResolveRipRelative(uintptr_t instruction, int displacementOffset,
                             int instructionLength) {
    if (instruction == 0 || displacementOffset < 0 || instructionLength <= 0) {
        return instruction;
    }

    const void* displacementAddress =
        reinterpret_cast<const void*>(instruction + displacementOffset);
    if (!IsReadable(displacementAddress, sizeof(int32_t))) {
        return 0;
    }

    int32_t displacement = 0;
    std::memcpy(&displacement, displacementAddress, sizeof(displacement));

    // rip points at the next instruction when the displacement is applied.
    return instruction + static_cast<uintptr_t>(instructionLength) +
           static_cast<intptr_t>(displacement);
}

uintptr_t FollowPointerChain(uintptr_t base,
                             const std::vector<int64_t>& offsets) {
    uintptr_t address = base;
    for (size_t step = 0; step < offsets.size(); ++step) {
        const uintptr_t slot =
            address + static_cast<uintptr_t>(offsets[step]);
        if (!IsReadable(reinterpret_cast<const void*>(slot), sizeof(uintptr_t))) {
            GVR_WARN("pointer chain broke at step %zu (0x%llX not readable)",
                     step, static_cast<unsigned long long>(slot));
            return 0;
        }
        std::memcpy(&address, reinterpret_cast<const void*>(slot),
                    sizeof(address));
        if (address == 0) {
            GVR_WARN("pointer chain hit a null at step %zu", step);
            return 0;
        }
    }
    return address;
}

bool IsReadable(const void* address, size_t size) {
    if (address == nullptr || size == 0) {
        return false;
    }
    constexpr DWORD kReadable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                                PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                                PAGE_EXECUTE_WRITECOPY;
    return RegionAllows(address, size, kReadable);
}

bool IsWritable(const void* address, size_t size) {
    if (address == nullptr || size == 0) {
        return false;
    }
    constexpr DWORD kWritable = PAGE_READWRITE | PAGE_WRITECOPY |
                                PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    return RegionAllows(address, size, kWritable);
}

}  // namespace fmvr::mem
