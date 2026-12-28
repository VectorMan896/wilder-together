#pragma once
// PCC buildings (issue #30), step 1: a log-only probe (docs/re/structures.md). Every 10 s, with the player in the
// world, it asks the game for the structures within 500 m of the player (the script function
// CollectConstructionsInRadius) and logs each one that appears or goes: its construction id, the type and category
// packed in the id, the entity's class and position. Two players' logs side by side then show whether the same
// structure has the same id in both worlds, and what building one adds. Reads only.

// Sharing (#15, #30): each structure of a shared kind (net/structures.hpp) that the manager registers as yours goes to
// the others as a world event, and so does its removal. Theirs are made here with the game's own recipe as another
// player's (owner 2), which keeps them out of your save. The host keeps the others' in ds2coop-structures.txt next to
// the game, makes them again in each session and gives the whole list to every guest who connects.

#include <cstdint>
#include <vector>

#include "net/events.hpp"

namespace ds2coop::constructprobe {

// Game thread: a partner's structure event. Put on the list; made or removed once you are in the world (Tick).
// Frame thread. `add`: placed just now, or from the host's list; false: a change to one the host knows (else not used).
void Apply(int player, const net::WorldEvent& e, bool add);
// What is paid into one of the game's own postboxes or safehouses: a guest's payment, or the host's total.
void ApplyStation(int player, const net::WorldEvent& e);
// Guest: another host's list begins: what stands in your world is your own until that list has it.
void NewHost(bool world_goes = false);  // world_goes: another world is loaded, nothing is left to take down in this one

// The Post Boxes and safehouses players built that stand in this world, for their cargo (posts.cpp). Any thread.
struct BuiltBox {
    std::uint32_t node = 0, id = 0;  // its cargo node's id and its construction id, both of this game only
    double pos[3] = {};
    bool copy = false;  // another player's
};
std::vector<BuiltBox> BuiltBoxes();
bool IsBuiltBox(std::uint32_t node);

// The game's missions, as last seen when it told them something; null before. Any thread.
void* Missions();

// Start-up thread, before hooks::EnableAll: hooks the manager's register and its own-list pass (log only).
void Install();

// Game thread, each frame (the player entity, or null).
void Tick(void* local_entity, unsigned long long now_ms);

}  // namespace ds2coop::constructprobe
