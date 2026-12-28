// Includes code from Stranded Together 2 by TrollTaylor, https://github.com/TrollTaylor/stranded-together-2
#pragma once
// What a guest's game does about a worn section of a road or a monorail while in a copy of the host's world: plain logic the tests can check.
// Copyright (C) 2026 TrollTaylor and contributors, GPL-3.0: after Stranded Together 2 v0.4.0, native/mod/features/world_rules.hpp (GuestTrack),
// see THIRD-PARTY-NOTICES.txt. Changed for this mod: only the wear (sections are finished by their materials), and small repairs add up.
#include <cmath>

namespace ds2coop::worldshare {

enum class Track { nothing, tell, set };
// Condition 0..100. `here` now; `last` the lowest since it was told or set; `host` the host's; `waiting`: a repair of yours is on its way there.
// Rain wears a section in every game, but only the host's counts. Nothing but the player's own work makes it better here.
inline Track GuestTrack(float here, float last, float host, bool waiting) {
    if (here > last + 0.5f) return Track::tell;
    if (waiting) return Track::nothing;
    return std::fabs(here - host) > 1 ? Track::set : Track::nothing;
}

}  // namespace ds2coop::worldshare
