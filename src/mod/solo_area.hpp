#pragma once
#include <cstdint>
#include "net/pose.hpp"

namespace ds2coop::solo {
// Pose-only sentinel. Never given to the game's area, travel or save functions.
inline constexpr std::uint16_t kPrivate = 0xfffe, kEncounter = 0xfffd;  // training; MemoriesOfCliff
enum class Mode { shared, training, encounter };

constexpr Mode FromState(std::uint64_t lo, std::uint64_t hi) {
    // EDSGameStateForScript names in featureprobe.cpp. Bits 55, 69, 70 and 84.
    if ((lo & (1ull << 55)) || (hi & ((1ull << 5) | (1ull << 6) | (1ull << 20)))) return Mode::training;
    // MemoriesOfCliff. Not Subspace or StaySubspace (9, 49): the cargo and cuff menus raise them too, in a shared boss fight as well.
    if (lo & (1ull << 50)) return Mode::encounter;
    return Mode::shared;
}

constexpr bool Apart(std::uint16_t a, std::uint16_t b) {
    // Two simultaneous VR sessions are independent, even in the same range.
    return a == kPrivate || b == kPrivate || a == kEncounter || b == kEncounter || net::OtherMap(a, b);
}

// The story's separate fights are maps of their own (docs/re/separate-fights.md): 400, 500 and 600, which the game itself groups (0xBE61E0).
constexpr bool FightMap(std::uint16_t area) { return area == 400 || area == 500 || area == 600; }
// The game goes to them in VR too, for these reasons (EDSAreaChangeReason).
constexpr bool Rematch(std::uint16_t area, std::uint8_t reason) { return FightMap(area) && reason >= 12 && reason <= 14; }
// A place the story takes one player to: the fights, and two maps (700, 710) that are not only for fights.
constexpr bool OwnPlace(std::uint16_t area) { return FightMap(area) || area == 700 || area == 710 || area == kEncounter; }

// Another player, as their poses tell: gone to a place of their own, and back in the world. Each only once it has lasted.
class Absence {
public:
    static constexpr unsigned long long kSureMs = 2000;
    enum class Now { nothing, left, back };
    Now See(const net::Pose& p, unsigned long long now) {
        // On your own map (kElsewhere is off) you see them: nothing to tell.
        const bool left = OwnPlace(p.area) && (p.flags & net::Pose::kElsewhere);
        const bool back = (p.area == net::kAreaMexico || p.area == net::kAreaAustralia) && (p.flags & (net::Pose::kHasEntity | net::Pose::kElsewhere)) &&
                          !(p.flags & net::Pose::kInCutscene);
        if (!(away_ ? back : left)) return since_ = 0, Now::nothing;
        if (!since_) since_ = now;
        if (now - since_ < kSureMs) return Now::nothing;
        since_ = 0, away_ = !away_;
        return away_ ? Now::left : Now::back;
    }
    bool Away() const { return away_; }

private:
    bool away_ = false;
    unsigned long long since_ = 0;
};
}  // namespace ds2coop::solo
