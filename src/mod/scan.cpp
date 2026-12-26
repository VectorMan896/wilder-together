#include "mod/scan.hpp"

#include <windows.h>

#include <cstring>

namespace ds2coop::scan {

namespace {
int Hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
}  // namespace

std::optional<Pattern> Parse(const std::string& text) {
    Pattern p;
    std::size_t i = 0;
    while (i < text.size()) {
        if (text[i] == ' ') {
            ++i;
            continue;
        }
        std::size_t j = i;
        while (j < text.size() && text[j] != ' ') ++j;
        const std::string tok = text.substr(i, j - i);
        if (tok == "?" || tok == "??") {
            p.bytes.push_back(0);
            p.any.push_back(true);
        } else if (tok.size() == 2 && Hex(tok[0]) >= 0 && Hex(tok[1]) >= 0) {
            p.bytes.push_back(static_cast<std::uint8_t>(Hex(tok[0]) * 16 + Hex(tok[1])));
            p.any.push_back(false);
        } else {
            return std::nullopt;
        }
        i = j;
    }
    // must have a fixed first byte (fast search) and at least one byte
    if (p.bytes.empty() || p.any.front()) return std::nullopt;
    return p;
}

std::vector<std::size_t> FindAll(const std::uint8_t* data, std::size_t size, const Pattern& p, std::size_t max) {
    std::vector<std::size_t> out;
    const std::size_t n = p.bytes.size();
    if (n > size) return out;
    for (std::size_t at = 0; at + n <= size; ++at) {
        if (data[at] != p.bytes[0]) continue;
        std::size_t k = 1;
        while (k < n && (p.any[k] || data[at + k] == p.bytes[k])) ++k;
        if (k == n) {
            out.push_back(at);
            if (out.size() >= max) break;
        }
    }
    return out;
}

std::vector<Range> CodeRanges(const void* module_base) {
    std::vector<Range> out;
    const auto* base = static_cast<const std::uint8_t*>(module_base);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return out;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return out;
    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec)
        if (sec->Characteristics & IMAGE_SCN_MEM_EXECUTE)
            out.push_back(Range{base + sec->VirtualAddress, sec->Misc.VirtualSize});
    return out;
}

}  // namespace ds2coop::scan

namespace ds2coop::scan {

Located Locate(const std::vector<Range>& code, const Target& t) {
    Located r;
    if (!t.pattern || !*t.pattern) {
        r.error = "no pattern yet";
        return r;
    }
    const auto p = Parse(t.pattern);
    if (!p) {
        r.error = "bad pattern";
        return r;
    }
    const std::uint8_t* hit = nullptr;
    std::size_t hits = 0;
    for (const Range& range : code) {
        for (std::size_t at : FindAll(range.begin, range.size, *p, 2)) {
            if (!hit) hit = range.begin + at;
            ++hits;
        }
        if (hits > 1) break;
    }
    if (hits == 0) {
        r.error = "pattern not found (another game version?)";
        return r;
    }
    if (hits > 1) {
        r.error = "pattern matches more than once (make it longer)";
        return r;
    }
    const std::uint8_t* at = hit + t.offset;
    if (t.read == Read::at_match) {
        r.address = reinterpret_cast<std::uintptr_t>(at);
    } else {
        std::int32_t rel;
        std::memcpy(&rel, at, sizeof(rel));
        r.address = reinterpret_cast<std::uintptr_t>(at + 4 + t.after) + static_cast<std::intptr_t>(rel);
    }
    return r;
}

}  // namespace ds2coop::scan
