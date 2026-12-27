#pragma once
// The other players on the map (docs/re/map-markers.md; net/markers.hpp): each is an icon with their name, their map markers and routes are
// on your map too, the markers also in the HUD. Your own markers (the game's DSUserMarker pool, 5 sets of 20 points) are sent to them.
// Nothing of theirs is ever one of the game's markers: icons and lines are added each time the game collects its own, so none can take one
// of your sets or stay in a save.
namespace ds2coop::markers {

void Install();  // before hooks::EnableAll; a part whose addresses are missing stays off

// Game thread, every frame. `in_world`: your character is there and nothing loads.
void Tick(unsigned long long now_ms, bool in_world);

}  // namespace ds2coop::markers
