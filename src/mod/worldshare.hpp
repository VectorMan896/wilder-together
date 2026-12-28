#pragma once
// The corpus (with its tips) and the wear of roads and monorails, the same for everyone in the host's world (docs/re/st2-0.4.0-compare.md, 4 and 5).
// The host sends both with its other tables (worldcheck.cpp); a guest asks the host for what it found or repaired, through the shared list.
#include <vector>

#include "net/events.hpp"
#include "net/worldtable.hpp"

namespace ds2coop::worldshare {

// Game thread, in a settled world.
std::vector<net::TableRow> Corpus();
std::vector<net::TableRow> Tracks();
// Guest: a whole table of the host came.
void Take(const net::WholeTable& host, unsigned long long now);
// Guest, every frame; `here`: you are in the host's world; `settled`: no scene, terminal or load.
void Tick(bool here, bool settled, unsigned long long now);
// Host: a guest found an entry or repaired a section.
void Asked(int player, const net::WorldEvent& e);

}  // namespace ds2coop::worldshare
