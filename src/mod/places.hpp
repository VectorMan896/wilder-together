#pragma once
// Hot springs with several players (public #42, docs/re/hot-springs.md): one that a player digs is there for all, and a partner who bathes is
// seen so. And whether a sandstorm is the same for players who stand together (public #18). Logs: [spring], [bath], [sandstorm].
#include "mod/game.hpp"
#include "net/events.hpp"

namespace ds2coop::places {

// Game thread.
void Tick(void* entity, const game::GameState& world, unsigned long long now);
void Apply(int player, const net::WorldEvent& e, unsigned long long now);  // what another player told
void NoteEntity(void* entity);                                             // an entity the game just built
bool Bathing(int player);                                                  // the session's player number

}  // namespace ds2coop::places
