#pragma once
// Chiral creatures (public #47, docs/re/chiral-creatures.md).
//   Those on you are told to the others, who see the same ones on your body: to look at only.
//   The swarms near you are told to the others with the test tools on, and each game compares them with its own.
#include "net/events.hpp"

namespace ds2coop::creatures {

void NoteEntity(void* entity);  // game thread: an entity the game just built
void Apply(int player, const net::WorldEvent& e);  // game thread: a swarm of another player
void Tick(void* local_entity, bool loading, unsigned long long now);  // game thread, each frame
bool IsOurs(const void* entity);  // game thread: a creature made here for a body

}  // namespace ds2coop::creatures
