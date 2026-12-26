#pragma once
// Map markers between players (docs/re/map-markers.md; net/markers.hpp). Your player map markers (the X markers: the
// game's DSUserMarker pool in the marker manager, 5 sets of 20 points) are sent to the other players; theirs are added
// to your map through the game's own add (user_marker_add), each partner set in a free set of yours, and removed the
// same way when they clear it, leave or the session ends. A partner marker you clear yourself stays off until that
// player changes it. The game has no colour per marker: a partner's shows as one of your sets (its letter).
namespace ds2coop::markers {

// Game thread, each frame with your character in the world (not while loading).
void Tick(unsigned long long now_ms);

}  // namespace ds2coop::markers
