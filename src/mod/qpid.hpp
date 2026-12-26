#pragma once
// Network areas (docs/re/progress-sync-spec.md part c, docs/re/area-sync.md). The host reads its area table every 5 s
// and sends it (net/qpid.hpp); a guest connects each area the host has connected and it has found but not connected,
// and raises its network level to the host's, with the game's own script setters. Never lowers anything.

namespace ds2coop::qpid {

// Start-up thread. `apply`: ini area_sync (a guest applies the host's areas; the host always sends).
void Install(bool apply);
// Game thread, including frames without a player so loads invalidate old snapshots.
void Tick(unsigned long long now_ms, const void* entity);

}  // namespace ds2coop::qpid
