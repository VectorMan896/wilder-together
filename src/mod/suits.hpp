#pragma once
// Swap your own suit from the F12 menu (the owner, 2026-12-12). Asks the game the way it asks itself: your
// DSPlayerStreamingControlComponent (entity+0x5700) reads its wanted suit from +0x70 in its update (0xE56660,
// state 0: +0x6E, a forced suit, wins when not 9; else +0x70 is taken and reset to 9), then streams and installs it
// (with the menu preview and GameFact_CurrentModelType). Requests from any thread; Tick runs on the game thread.

#include <string>
#include <vector>

namespace ds2coop::suits {

struct Suit {
    int type = 0;           // EDSPlayerModelType
    const char* name = "";
};

std::vector<Suit> Available();  // the suits in your player's suit table (empty before you are in the world)
int Current();                  // the suit you wear, or -1
void Request(int type);
std::string LastNote();

void Tick(void* local_entity);

}  // namespace ds2coop::suits
