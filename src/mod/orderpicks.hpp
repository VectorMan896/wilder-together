#pragma once
// A story order's To-Do moves on for every player when its cargo is picked up, whoever picks it up (issue #31,
// docs/re/posts-sync.md "IsAllBaggagesCarriedByPlayer"). The game keeps a list of an order's own pieces; a guest's order
// never made any, so its scripts always hear "not all picked up". The host sends which pieces were (net/picks.hpp); a
// guest's scripts get that answer, and hear of each pick-up with the game's own message. No cargo is touched.

#include <cstdint>

namespace ds2coop::orderpicks {

// Start-up thread, before hooks::EnableAll.
void Install();
// Game thread, including frames without a player.
void Tick(unsigned long long now_ms, const void* entity);
// Guest: whether the host has picked up the order piece with this link.
bool HostHas(std::uint64_t link);

}  // namespace ds2coop::orderpicks
