#pragma once
// Teleport tools for testing (the F12 menu's "Places" section): save where you stand to ds2coop-spots.txt and go to a
// saved spot (back 2026-12-13, the owner: open a save where you stand at the terminal, save the spot, load the save
// with the order, go there). The Magellan warp (MagellanRequestPlayerWarpInside) stays out of the menu.
// Requests come from any thread; Tick runs them on the game thread. docs/re/hidden-features.md.

#include <cstdint>
#include <string>
#include <vector>

namespace ds2coop::game {
struct WorldTransform;
}

namespace ds2coop::teleport {

// Game thread: puts you at `at` on map `area`. On another continent the game loads that one. Null when done or asked for, else why not.
const char* Go(void* entity, const game::WorldTransform& at, std::uint16_t area);

// Appends "x y z   saved <time>   area <map>[   name: <name>]" to ds2coop-spots.txt (next to the game).
void RequestSaveSpot(const std::string& name = {});
void RequestGoTo(double x, double y, double z, std::uint16_t area);
std::uint16_t SpotArea(const std::string& line);  // the map it is on (net::kAreaUnknown in older lines)
void RequestMagellanInside();
std::vector<std::string> SavedSpots();       // ds2coop-spots.txt's lines, newest first (at most 30)
// Menu thread: the spot with this exact line (as SavedSpots gave it) removed, or given a name (empty: name removed).
void DeleteSpot(const std::string& line);
void RenameSpot(const std::string& line, const std::string& name);
std::string SpotName(const std::string& line);  // its name, or empty
std::string LastNote();                     // what the last request did, for the menu

// Game thread, each frame (the player entity, or null).
void Tick(void* local_entity);

}  // namespace ds2coop::teleport
