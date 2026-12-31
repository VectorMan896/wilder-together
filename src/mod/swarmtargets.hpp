#pragma once
// Swarms of chiral creatures go for the nearest player, a partner's body included (public #47, docs/re/chiral-creatures.md).
// Only where the swarm runs is changed. Its attack still looks for you alone, so it does nothing to a body or, from there, to you.
// And one that another game's player has roused is roused here too, by what a hit on it does: it was calm, as only this game's player counted.
#include "net/events.hpp"

namespace ds2coop::swarmtargets {

void Install();
void Tick(void* local_entity, unsigned long long now);  // game thread, each frame: who can be a target now, and the self checks

// Game thread. Can what goes for you go for the body in this slot now? Not one that is hidden, in the room, or whose player is in a scene,
// a load, a vehicle or another area.
bool CanBeTarget(int slot, unsigned long long now, double pos[3]);
void Chasing(int player, const net::WorldEvent& e);  // game thread: that player's swarm chases

}  // namespace ds2coop::swarmtargets
