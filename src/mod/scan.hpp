#pragma once
// Byte-pattern search, so one mod build works on every build of the game exe that has the same code (Steam and Epic).
// A pattern is hex bytes separated by spaces, "?" or "??" for a byte that may be anything: "48 8B 05 ?? ?? ?? ?? 48 85 C0".
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace ds2coop::scan {

struct Pattern {
    std::vector<std::uint8_t> bytes;
    std::vector<bool> any;  // true: this byte is a wildcard
};

std::optional<Pattern> Parse(const std::string& text);

// Offsets of matches in [data, data + size), at most `max` of them.
std::vector<std::size_t> FindAll(const std::uint8_t* data, std::size_t size, const Pattern& p, std::size_t max = 2);

// The executable sections of a module loaded in this process.
struct Range {
    const std::uint8_t* begin;
    std::size_t size;
};
std::vector<Range> CodeRanges(const void* module_base);

}  // namespace ds2coop::scan

namespace ds2coop::scan {

// One thing the mod needs from the game exe, found by pattern.
enum class Read {
    at_match,  // the address is match + offset
    rel32,     // the int32 at match + offset is relative to the end of its instruction (call / jmp / rip-relative)
};
struct Target {
    const char* name;
    const char* pattern;     // must match exactly once in the exe's code
    std::ptrdiff_t offset = 0;
    Read read = Read::at_match;
    int after = 0;           // rel32: instruction bytes after the int32 (an immediate, e.g. 1 for cmp byte [rip+x], 1)
};
struct Located {
    std::uintptr_t address = 0;  // 0 when not found
    std::string error;           // why not
};
Located Locate(const std::vector<Range>& code, const Target& t);
// The same answers for many targets, in one pass over the code (one pass for each took 21 s and more at every start).
std::vector<Located> LocateAll(const std::vector<Range>& code, const std::vector<Target>& targets);

}  // namespace ds2coop::scan
