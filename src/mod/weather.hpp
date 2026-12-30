#pragma once
// Weather (issue #35, docs/re/weather.md). Sync: each world rolls its own forecasts, so the host's table (the forecast
// type, window and weather timeline of each region of the map it is on) goes to the guests every 2 s (net/weather.hpp)
// and each guest writes it into its own manager, the window moved into its own game seconds, while it is on the same
// map. A guest's own re-rolls are overwritten again within a second.
// Probe: Logs each call of the DSWeatherManager script
// setters with its arguments (who changes weather, and how: story scripts, BT areas), and every 10 s, or at once when
// it changes, the manager's state: the forecast slot, its timers, the player's weather region and that region's
// entry, and the 64 regions' forecast types in the current slot. Two players' logs side by side then show what
// differs between worlds and what a sync has to send. Only the live map sample changes during a shower.

namespace ds2coop::weather {

// Start-up thread, before hooks::EnableAll.
void Install();
int ActiveMap();
// Game thread, each frame, with the player in the world: the probe, and the sync (host: send; guest: apply).
void Tick(unsigned long long now_ms);
// Ten-second live weather at the cast position. One slot per source, local player = -1.
bool Rain(int player, const double pos[3], int map, unsigned long long ms);
bool RainHere(const double pos[3], unsigned long long ms, int* region, int* map);

}  // namespace ds2coop::weather
