#pragma once
// A partner gets a knocked-out player up again (VectorMan896/wilder-together#31, docs/re/rescue-window.md). Dev edition until it was seen in the game.
// The game's own knock-out state waits 1 s, then decides once whether the MULEs take the player away. While a partner can still come, that second
// does not run out; with a partner beside them for 3 s the decision is "nobody takes them" and the game's own getting up follows.
// The same after 0 health (shot, or hit by BTs), by the way the game keeps for its own resuscitation device.
#include <array>

#include "mod/game.hpp"
#include "net/party.hpp"
#include "net/pose.hpp"

namespace ds2coop::rescue {
void Install();  // start-up thread
// Game thread, from the party's tick (every 50 ms while connected). metres: -1 not known.
void Tick(void* entity, const game::GameState& w, const net::Pose& pose, unsigned long long now, const std::array<net::Party, 4>& peers,
          unsigned fresh, const double* metres, int me);
void Reset();  // nobody is connected any more
bool Visible();
void Draw();  // the drawing thread
}  // namespace ds2coop::rescue
