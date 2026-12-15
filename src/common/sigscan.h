#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fmvr::mem {

struct ModuleRange {
    uintptr_t base = 0;
    size_t size = 0;

    bool Contains(uintptr_t address) const {
        return address >= base && address < base + size;
    }
    bool valid() const { return base != 0 && size != 0; }
};

// The game executable itself.
ModuleRange MainModule();

// The executable's code section. Scanning only .text is both faster and safer:
// data sections contain float constants that match half the patterns anyone
// writes by hand.
ModuleRange CodeSection(const ModuleRange& module);

// IDA-style byte pattern: "48 8B 05 ?? ?? ?? ?? 0F 28 48".
// '?' and '??' are both accepted as wildcards.
struct Pattern {
    std::vector<uint8_t> bytes;
    std::vector<bool> wildcard;

    bool empty() const { return bytes.empty(); }
    size_t size() const { return bytes.size(); }
};

bool ParsePattern(const std::string& text, Pattern* out);

// Returns the address of the first match, or 0.
uintptr_t Scan(const Pattern& pattern, const ModuleRange& range);

// Counts matches. Used at startup to warn about ambiguous signatures -- a
// pattern that matches twice will resolve to the wrong one half the time after
// the next game patch.
size_t CountMatches(const Pattern& pattern, const ModuleRange& range,
                    size_t limit = 8);

// Turns a rip-relative operand into an absolute address:
//   target = instructionEnd + *(int32_t*)(instruction + displacementOffset)
uintptr_t ResolveRipRelative(uintptr_t instruction, int displacementOffset,
                             int instructionLength);

// Follows a chain of dereferences, checking readability at every step, so a
// stale offset produces a log line instead of an access violation.
uintptr_t FollowPointerChain(uintptr_t base, const std::vector<int64_t>& offsets);

bool IsReadable(const void* address, size_t size);
bool IsWritable(const void* address, size_t size);

}  // namespace fmvr::mem
