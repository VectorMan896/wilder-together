#pragma once
// The hook of a sticky gun and its line, as the others see them (public 49; docs/re/vehicle-combat.md, "The hook and its line"). The shooter's
// game tells where its hook is; the others show the game's own hook there, its line drawn to the gun of the copy. It is never launched: what
// makes a hook fly, catch and pull is not run for it. Dev edition only until it was seen in the game.

namespace ds2coop::hookline {

// Start-up thread, before hooks::EnableAll.
void Install();
// Game thread, each frame, after the bodies, their guns and truckguns::Tick.
void Tick(void* local_entity, unsigned long long now_ms);

}  // namespace ds2coop::hookline
