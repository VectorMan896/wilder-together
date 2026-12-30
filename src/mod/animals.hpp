#pragma once
// The wild animals, one world for everyone (docs/re/animals.md, public #43). An animal one player catches goes from the others' worlds,
// by the number the game itself keeps it under; the cargo it became is the catcher's one piece (floor.cpp shares it once it is put down).
#include "net/events.hpp"

namespace ds2coop::animals {

// Game thread, every frame. `player`: your entity, or null.
void Tick(void* player, bool loading, unsigned long long now);
// Game thread: another player's event.
void Apply(int player, const net::WorldEvent& e, unsigned long long now);

}  // namespace ds2coop::animals
