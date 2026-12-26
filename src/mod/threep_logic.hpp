#pragma once
// The three-player test kit's pure helpers (docs/three-player.md, "Test plan"): names and the one-line summaries the
// [3p] logger writes, with no game or network code, so the tests can check them.
#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace ds2coop::threep {

// Message types 0..31 (docs/link-protocol.md): counted per type in the [3p] summary.
inline constexpr int kTypes = 32;

// A message type's short name for the log ("pose+anim", "pick-ups", ...); "type N" for one without a name.
inline const char* TypeName(int type) {
    switch (type) {
        case 31: return "list";
        case 1: return "pose";
        case 2: return "pose+anim";
        case 3: return "gear";
        case 4: return "cargo";
        case 5: return "backpack";
        case 6: return "dirt";
        case 7: return "ground";
        case 8: return "claims";
        case 9: return "pick-ups";
        case 10: return "pulses";
        case 11: return "roster";
        case 12: return "orders";
        case 13: return "name";
        case 14: return "enemies";
        case 15: return "repair";
        case 16: return "worn parts";
        default: return nullptr;
    }
}

// "pose+anim 300, gear 10, pulses 4" (types with a count, in type order) into `out`; "none" when all are 0. Returns
// the length written (cut at `size` - 1, always terminated).
inline int FormatTypeCounts(const std::uint32_t (&counts)[kTypes], char* out, std::size_t size) {
    if (!size) return 0;
    out[0] = 0;
    int len = 0;
    for (int t = 0; t < kTypes; ++t) {
        if (!counts[t] || static_cast<std::size_t>(len) + 1 >= size) continue;
        const char* name = TypeName(t);
        const std::size_t room = size - static_cast<std::size_t>(len);
        const int n = name ? std::snprintf(out + len, room, "%s%s %u", len ? ", " : "", name, counts[t])
                           : std::snprintf(out + len, room, "%stype %d %u", len ? ", " : "", t, counts[t]);
        if (n < 0) break;
        len = static_cast<std::size_t>(n) >= room ? static_cast<int>(size - 1) : len + n;
    }
    if (!len) len = std::snprintf(out, size, "none");
    if (static_cast<std::size_t>(len) >= size) len = static_cast<int>(size - 1);
    return len;
}

// A pose's age for the summary: "0.1 s", "12 s", or "never" (no pose since the player connected).
inline void FormatAge(bool have, unsigned long long age_ms, char* out, std::size_t size) {
    if (!have) std::snprintf(out, size, "never");
    else if (age_ms < 10000) std::snprintf(out, size, "%.1f s", static_cast<double>(age_ms) / 1000.0);
    else std::snprintf(out, size, "%llu s", age_ms / 1000);
}

}  // namespace ds2coop::threep
