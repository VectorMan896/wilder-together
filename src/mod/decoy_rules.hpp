#pragma once
// When another player's hologram stands in this game (decoys.cpp, docs/re/decoy-sync.md). Without the game, for the tests.
#include <cmath>
#include <cstdint>
#include <cstdlib>

namespace ds2coop::decoys {

inline constexpr std::uint16_t kPlainProjectile = 215;  // its throw is copied already (throws.cpp): the copy may project by itself
inline constexpr unsigned long long kOwnCopyMs = 1500;  // so long that copy has for it
inline constexpr unsigned long long kSilentMs = 3000;   // nothing heard of that player's holograms: gone
inline constexpr double kShowWithin = 250, kKeepWithin = 300;  // metres from you: further out the ground is not loaded
inline constexpr double kSamePlace = 3;                        // metres: a device of this game's own there is the same one

struct Seen {
    bool listed = false;     // in that player's newest list
    bool same_area = false;  // you are both on that map, and this game is not loading
    unsigned long long silent_ms = 0, known_ms = 0;  // since their last list; since this hologram was first heard of
    double from_you = 0;
    std::uint16_t projectile = 0;
    bool stands = false;     // our hologram for it is there now
    bool projected = false;  // a copied device of this game projects at that place
};
inline bool Shows(const Seen& s) {
    if (!s.listed || !s.same_area || s.silent_ms > kSilentMs || s.projected) return false;
    if (!(s.from_you < (s.stands ? kKeepWithin : kShowWithin))) return false;
    return s.stands || s.projectile != kPlainProjectile || s.known_ms >= kOwnCopyMs;
}

// Both games showed it for the same time, within a second. ages: the thrower's, in the first and the last list here.
inline bool SameLife(unsigned long long shown_ms, std::uint32_t first_age, std::uint32_t last_age) {
    return std::llabs(static_cast<long long>(shown_ms) - (static_cast<long long>(last_age) - first_age)) <= 1000;
}

}  // namespace ds2coop::decoys
