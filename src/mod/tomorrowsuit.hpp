// Includes code from Stranded Together 2 by TrollTaylor, https://github.com/TrollTaylor/stranded-together-2
#pragma once
// Tomorrow's porter suit in the colour or pattern the player chose for Sam's (docs/re/st2-0.4.0-compare.md, "The suit").
// Copyright (C) 2026 TrollTaylor and contributors, GPL-3.0: adapted from Stranded Together 2 v0.4.0, native/mod/features/players_suit.cpp and
// players_suit_rules.hpp, see THIRD-PARTY-NOTICES.txt. Changed for this mod: the choice is read from the player's body, which has it already.
#include <cstdint>

namespace ds2coop::tomorrowsuit {

inline constexpr std::uint8_t kPlain = 1, kColours = 23, kGold = 30, kMirror = 31, kPizza = 9, kAsus = 13, kPatterns = 15;
struct Dress {
    std::uint8_t pattern = 0, colour = kPlain, hood = kPlain;
    bool operator==(const Dress&) const = default;
};
// From what Sam wears (0 no pattern; a colour's number, 30 and 31 the metals). Two suits and two metals are painted for Sam's suit alone:
// hers gets the colours that come nearest.
constexpr Dress DressFor(std::uint8_t pattern, std::uint8_t colour) {
    if (pattern == kPizza) return {0, 8, 5};
    if (pattern == kAsus) return {0, 2, 2};
    if (pattern && pattern < kPatterns) return {pattern, kPlain, kPlain};
    if (colour == kGold) return {0, 7, 7};
    if (colour == kMirror) return {0, 8, 8};
    if (colour < kPlain || colour > kColours) colour = kPlain;
    return {0, colour, colour};
}

// Game thread, each frame: `made` is Tomorrow's character, worn by `player` (you, or a partner's body).
void Tick(void* made, void* player, unsigned long long now);

}  // namespace ds2coop::tomorrowsuit
