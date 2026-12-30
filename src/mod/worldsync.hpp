#pragma once
// The shared world's list (net/worldlist.hpp) in this game: the host publishes its placed structures and signs, a guest
// keeps in step with it and asks for its own changes. constructprobe and signprobe do the work in the world.

#include <vector>

#include "net/worldlist.hpp"

namespace ds2coop::worldsync {

enum Source { kStructures = 0, kSigns = 1, kStations = 2, kShelves = 3 };

// Host, any thread: an entry's permanent id; the whole list of one source as it is now.
std::uint32_t NewId();
void Publish(Source source, const std::vector<net::ListItem>& items);
// Guest, any thread: a change of yours for the host to make, repeated until it has. Nothing while no host is known.
void Ask(net::AskOp op, std::vector<net::WorldEvent> events);
// Guest: you are in a host's world: its whole list came in, and you have not been away from it for kAwayMs.
bool HostWorld();
// Guest: goes up with each host's world entered.
unsigned HostWorlds();
// Frame thread, every frame.
void Tick(unsigned long long now_ms);

}  // namespace ds2coop::worldsync
