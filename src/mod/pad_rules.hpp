#pragma once
// Which controller presses use the worn character's power, without the game (pad.cpp reads the buttons). The buttons are those of
// "Sam's Dooms - Teleportation and Tar transport" by Osiyossmusic (the owner, 2026-12-31); Rainy, who is not in it, has Tomorrow's.
//   Fragile   square twice, or L1 held and cross twice: jump; R1 twice: back
//   Tomorrow  L3 + R3: down, and up again; square also brings her up
//   Rainy     L3 + R3

#include <array>
#include <cstdint>

#include "mod/perks.hpp"

namespace ds2coop::pad {
using perks::Character;
using perks::Time;

// The places in the game's list of button values, 0 to 255 each (docs/re/controller-input.md).
enum Button { right, left, up, down, triangle, circle, cross, square, l1, l2, r1, r2, l3, r3, options, touchpad, kButtons };
inline constexpr const char* kNames[kButtons] = {"right", "left", "up", "down", "triangle/Y", "circle/B", "cross/A", "square/X",
                                                 "L1/LB", "L2/LT", "R1/RB", "R2/RT", "L3/LS", "R3/RS", "options/menu", "touchpad/view"};

enum class Act { none, power, jump, back };  // power: what the key does

struct Presses {
    static constexpr Time kTwiceMs = 350;
    std::array<bool, kButtons> was{}, hidden{};
    std::array<Time, kButtons> first{};  // the first press of two

    // `v`: the game's values. A press that used a power is set to 0 until it is let go, so that the game does not act on it too.
    // `who`: none while no power can be used. `under`: Tomorrow is under the ground.
    Act Feed(std::uint8_t* v, Time now, Character who, bool under) {
        std::array<bool, kButtons> is{}, edge{};
        for (int b = 0; b < kButtons; ++b) {
            is[b] = v[b] >= 128, edge[b] = is[b] && !was[b];
            if (!is[b]) hidden[b] = false;
        }
        was = is;
        const auto twice = [&](Button b, bool counts) {
            if (!edge[b]) return false;
            const bool second = counts && first[b] && now - first[b] <= kTwiceMs;
            first[b] = counts && !second ? now : 0;
            return hidden[b] = second;
        };
        Act act = Act::none;
        if (who == Character::fragile) {
            // Each is asked: a press must be remembered whatever the others say.
            const bool ahead = twice(square, true), aimed = twice(cross, is[l1]), home = twice(r1, true);
            act = ahead || aimed ? Act::jump : home ? Act::back : Act::none;
        } else {
            first = {};
            if ((who == Character::tomorrow || who == Character::rainy) && is[l3] && is[r3] && (edge[l3] || edge[r3]))
                act = Act::power, hidden[l3] = hidden[r3] = true;
            else if (who == Character::tomorrow && under && edge[square]) act = Act::power, hidden[square] = true;
        }
        for (int b = 0; b < kButtons; ++b)
            if (hidden[b]) v[b] = 0;
        return act;
    }
};
}  // namespace ds2coop::pad
