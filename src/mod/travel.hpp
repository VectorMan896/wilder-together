#pragma once
// Fast travel with several players (public #22, docs/re/fast-travel.md). Logs every step of the game's own trip ([travel]), asks the
// others "travel together?", and takes who says yes to the traveller once that one walks there. Never without a yes.
#include <string>

#include "mod/game.hpp"
#include "net/events.hpp"

namespace ds2coop::travel {

void Install();
// Game thread, every frame.
void Tick(void* entity, const game::GameState& world, unsigned long long now);
void Apply(int player, const net::WorldEvent& e, unsigned long long now);  // game thread: what another player told
// Game thread: asks you with these words whether to go to a player who can be reached now. False: you follow somebody already.
bool Ask(int player, const std::string& question, unsigned long long now);
// The drawing thread: the question on the screen.
bool Visible();
void Draw();

}  // namespace ds2coop::travel
