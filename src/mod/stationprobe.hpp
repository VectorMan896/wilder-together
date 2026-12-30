#pragma once
// Station and postbox cargo and materials: a log-only probe (docs/re/stations-sync.md). Every 2 s, with the player in the
// world, it reads each standing delivery base, shelter, safe house and postbox: its cargo node, how many pieces each slot
// holds and the materials in its own box, and the game's table of station materials. It logs each when first seen and
// when it changes. Two players' logs side by side show which ids and keys are the same in both worlds. Reads only.

namespace ds2coop::stationprobe {

// Frame thread, each frame (the player entity, or null).
void Tick(void* local_entity, unsigned long long now_ms);
// The cargo node of the nearest station, shelter, safe house or postbox within `metres`, or null. An empty one too.
void* CargoNodeNear(const double pos[3], double metres);

}  // namespace ds2coop::stationprobe
