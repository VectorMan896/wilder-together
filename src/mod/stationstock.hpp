#pragma once
// One stock of materials per station of the host's world (public #39, docs/re/stations-sync.md). The host's record is the stock: only the
// host's game produces. A guest's record follows it while no menu pick is open. What a guest picks in a station's menu is asked of the host
// at the moment the menu confirms: the confirm waits, the host takes it from its record, or refuses, and then the picks are undone.
// The same for the Post Boxes and safehouses players built, whose materials are in the structure itself.
// Only for a guest in the copy of the host's world; its own save files are closed there. Dev edition until run in the game.
namespace ds2coop::stationstock {
void Install();                                   // start-up thread
void Tick(bool ready, unsigned long long now);    // game thread, each frame. `ready`: a world stands and is not loading
}  // namespace ds2coop::stationstock
