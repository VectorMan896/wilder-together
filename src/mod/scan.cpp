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

namespace {
// The pattern of a target, or nothing and why in *error.
std::optional<Pattern> PatternOf(const Target& t, std::string* error) {
    if (!t.pattern || !*t.pattern) {
        *error = "no pattern yet";
        return std::nullopt;
    }
    auto p = Parse(t.pattern);
    if (!p) *error = "bad pattern";
    return p;
}

// What a target is, from its first match and how many there are (2: more than one).
Located FromHits(const Target& t, const std::uint8_t* hit, std::size_t hits) {
    Located r;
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

std::uint16_t PairAt(const std::uint8_t* at) {
    std::uint16_t pair;
    std::memcpy(&pair, at, sizeof(pair));
    return pair;
}
}  // namespace

Located Locate(const std::vector<Range>& code, const Target& t) {
    Located r;
    const auto p = PatternOf(t, &r.error);
    if (!p) return r;
    const std::uint8_t* hit = nullptr;
    std::size_t hits = 0;
    for (const Range& range : code) {
        for (std::size_t at : FindAll(range.begin, range.size, *p, 2)) {
            if (!hit) hit = range.begin + at;
            ++hits;
        }
        if (hits > 1) break;
    }
    return FromHits(t, hit, hits);
}

std::vector<Located> LocateAll(const std::vector<Range>& code, const std::vector<Target>& targets) {
    std::vector<Located> out(targets.size());
    // How often each pair of bytes is in the code: a pattern is only compared where its rarest pair is.
    std::vector<std::uint32_t> count(0x10000);
    for (const Range& range : code)
        for (std::size_t i = 0; i + 1 < range.size; ++i) ++count[PairAt(range.begin + i)];

    struct Wanted {
        std::size_t target;
        Pattern pattern;
        std::size_t pair_at = 0;  // where in the pattern its rarest pair is
        const std::uint8_t* hit = nullptr;
        std::size_t hits = 0;
    };
    std::vector<Wanted> wanted;
    std::vector<std::vector<std::size_t>> by_pair(0x10000);  // pair: the wanted ones to compare there
    std::vector<std::uint8_t> used(0x10000);
    for (std::size_t i = 0; i < targets.size(); ++i) {
        auto p = PatternOf(targets[i], &out[i].error);
        if (!p) continue;
        std::optional<std::size_t> best;
        for (std::size_t k = 0; k + 1 < p->bytes.size(); ++k)
            if (!p->any[k] && !p->any[k + 1] && (!best || count[PairAt(&p->bytes[k])] < count[PairAt(&p->bytes[*best])])) best = k;
        if (!best) {  // no two fixed bytes side by side
            out[i] = Locate(code, targets[i]);
            continue;
        }
        const std::uint16_t pair = PairAt(&p->bytes[*best]);
        by_pair[pair].push_back(wanted.size());
        used[pair] = 1;
        wanted.push_back(Wanted{i, std::move(*p), *best});
    }

    for (const Range& range : code)
        for (std::size_t i = 0; i + 1 < range.size; ++i) {
            const std::uint16_t pair = PairAt(range.begin + i);
            if (!used[pair]) continue;
            for (const std::size_t w : by_pair[pair]) {
                Wanted& want = wanted[w];
                const std::size_t n = want.pattern.bytes.size();
                if (want.hits > 1 || i < want.pair_at || range.size - (i - want.pair_at) < n) continue;
                const std::uint8_t* const at = range.begin + (i - want.pair_at);
                std::size_t k = 0;
                while (k < n && (want.pattern.any[k] || at[k] == want.pattern.bytes[k])) ++k;
                if (k < n) continue;
                if (!want.hit) want.hit = at;
                ++want.hits;
            }
        }
    for (const Wanted& w : wanted) out[w.target] = FromHits(targets[w.target], w.hit, w.hits);
    return out;
}

}  // namespace ds2coop::scan
