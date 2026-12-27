#pragma once
// The others' grenades and rockets (public issue 30; docs/re/throws.md). The thrower's game sends each launch of a
// thrown or launched object by its own player, and later where it ended; the others make the same one with that
// player's copy as its thrower, without harm. Log tag [throws].

namespace ds2coop::throws {

// Start-up thread, after game::Resolve: the hooks that keep a copy harmless. Without all of them nothing is made.
void Install();
// From combatprobe's detour of the game's throwable maker (any thread): `original` makes it.
void* OnCreate(void* params, void* (*original)(void*));
// Game thread, each frame: sends this player's launches and ends, makes and ends the others'.
void Tick(unsigned long long now);

}  // namespace ds2coop::throws
