#pragma once
// The weapons on a truck (public 49; docs/re/vehicle-combat.md). The driver's game tells what is fitted and what each arm does; the truck the
// others see gets the same weapons, points them the same way and shows the shots. There they never look for a target, fire or hook by themselves,
// and a shown shot hurts nobody: what is hit is the driver's game's. Dev edition only until it was seen in the game.
#include "mod/truckgun_rules.hpp"
#include "net/shots.hpp"

namespace ds2coop::truckguns {

// Start-up thread, before hooks::EnableAll.
void Install();
// Game thread, each frame, after vehicleprobe::Tick.
void Tick(unsigned long long now_ms);
// Game thread: the weapon fitted on that side (0 left, 1 right) of this truck, or null.
void* GunOf(const void* truck, int side);
// Any thread: a bullet was fired by `shooter` (as its record has it) with this gun. True when it is the truck you drive: the others are to see it.
bool OnBullet(const void* shooter, unsigned gun, const void* record);
// Game thread: another player's truck fired.
void Shot(int player, const net::Shot& s);

}  // namespace ds2coop::truckguns
