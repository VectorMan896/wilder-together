#pragma once
#include <cstdint>
#include <cstring>
#include <span>

namespace ds2coop::floor {

// Only an explicitly tracked, live main-pool record can override the
// display-copy filter (link 0: ordinary cargo). Do not alter a terminal or another real carrier.
inline bool RecoverMission(std::span<char> out, std::span<const char, 64> ground,
                           std::uint64_t expected, std::uint64_t current, std::uint64_t link,
                           std::uint64_t current_link, std::uint32_t flags, bool body) {
    if (out.size() < 0x172 || !expected || expected == ~0ull || expected != current ||
        link == ~0ull || link != current_link || (flags & 0xA)) return false;
    std::uint64_t saved = 0;
    std::memcpy(&saved, out.data() + 0xD0, sizeof(saved));
    if (saved != expected || (body ? out[0x171] != 2 : out[0x171] != 1)) return false;
    std::memcpy(out.data(), ground.data(), ground.size());
    std::memset(out.data() + 0xE0, 0xFF, 8);
    std::memset(out.data() + 0x110, 0xFF, 12);
    std::memset(out.data() + 0x142, 0, 2);
    out[0x171] = 1;
    return true;
}

// A reconnect may reuse only a mod-created mirror previously observed on
// this player. Same-name order cargo from the guest's own save is off limits.
struct ReturningPiece {
    std::uint64_t local, link;
    std::uint32_t name;

    bool Matches(std::uint64_t record, std::uint64_t current_link, std::uint32_t current_name,
                 std::uint64_t host_link, std::uint32_t host_name) const {
        return local != 0 && local != ~0ull && record == local && link && link != ~0ull &&
               link == current_link && link == host_link && name && name == current_name && name == host_name;
    }
};
}  // namespace ds2coop::floor
