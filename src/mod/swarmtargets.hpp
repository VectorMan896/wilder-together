#pragma once
// Swarms of chiral creatures go for the nearest player, a partner's body included (public #47, docs/re/chiral-creatures.md).
// Only where the swarm runs is changed. Its attack still looks for you alone, so it does nothing to a body or, from there, to you.
namespace ds2coop::swarmtargets {

void Install();
void Tick(void* local_entity, unsigned long long now);  // game thread, each frame: who can be a target now, and the self checks

}  // namespace ds2coop::swarmtargets
