#pragma once
#include <string>

#include "mod/ability_rules.hpp"

namespace ds2coop::abilities::fx {
// Game thread. A negative source is the local player.
void Play(int source, std::uint8_t step, const double pos[3], bool quiet = false);  // quiet: not logged
void Tick(Time now);
void HazardSound(const char* event,const double* pos,double distance,Time now);
// Slot zero is local. Other slots correspond to partner bodies. The effect stands at `pos` in the world; the one of
// `under` goes along with the body until `up`.
void Transition(int slot, void* body, std::uint8_t step, const double pos[3], Time now);
void TickVisuals(void* local, Time now, bool jumper);  // jumper: you wear Fragile, her jump's effects are loaded
// The jump's own effects are in: they bring their sound, Play is silent for a jump.
bool WarpReady();
// Any thread. The try-out in the overlay: plays effect `index` (from 1) of your character and Sam at your feet.
void Try(int index);
int Tried(std::string* name, int* count);
}  // namespace ds2coop::abilities::fx
