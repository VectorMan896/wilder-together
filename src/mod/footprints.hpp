#pragma once
// The other players' footprints (docs/re/footprints.md): the marks their bodies' steps make, and the trail a scan shows, both in the
// colour the game has for other players' footprints. Nothing is sent and nothing is saved. Dev edition until tested.
#include <cstdint>

namespace ds2coop::footprints {

void Install();  // start-up thread
// Game thread, each frame a body is placed: where, and whether its player is on foot.
void NoteBody(int slot, void* body, const double pos[3], bool on_foot, unsigned long long now);
void NoteScans(std::uint8_t scans);  // game thread, each frame: the count of your own scans
void Tick(void* local_entity, bool loading, unsigned long long now);  // game thread, each frame, after the bodies
// Your own steps in twelve colours, one after the other, to see which number is which colour. Any thread.
bool ColourTest();
void SetColourTest(bool on);

}  // namespace ds2coop::footprints
