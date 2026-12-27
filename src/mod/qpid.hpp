#pragma once
// Network areas (docs/re/progress-sync-spec.md part c, docs/re/area-sync.md). The host reads its area table every 5 s
// and sends it (net/qpid.hpp); a guest connects each area the host has connected and it has found but not connected,
// and raises its network level to the host's, with the game's own script setters. Never lowers anything.

#include <cstdint>
#include <vector>

namespace ds2coop::qpid {

// Start-up thread. `apply`: ini area_sync (a guest applies the host's areas; the host always sends).
void Install(bool apply);
// Game thread, including frames without a player so loads invalidate old snapshots.
void Tick(unsigned long long now_ms, const void* entity);

// A hand-in connects its area while the order finishes, only in the game of who hands it in, and the scenes that follow go by it.
// The player opened a terminal (game thread) / the areas connected since then.
void TerminalOpened();
std::vector<std::uint32_t> ConnectedSince();
// Whether one of these is connected here now.
bool AnyConnected(const std::vector<std::uint32_t>& areas);
// Game thread: another player's hand-in of an order finished here too connected these: connected here as well.
void Connect(const std::vector<std::uint32_t>& areas, int player);

}  // namespace ds2coop::qpid
