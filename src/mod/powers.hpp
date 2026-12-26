#pragma once
// Character powers (#59, docs/re/character-abilities.md). Levitation, using the player's own
// DSPlayerLevitateControlComponent through the game's Neil-fight script commands. Requests come from any thread;
// Tick runs them on the game thread and logs what the component does ([powers]).

#include <string>

namespace ds2coop::powers {

void RequestLevitate(int variant);  // 1: RequestLevitateControl_NeilBattle, 3: ..._Battle3
void RequestStopLevitate();
// Tar dive (Tomorrow): sink into the ground, travel hidden 15 m the way you face, come up there. Built from placing
// and hiding your body only (no game tar code); if you end up far below the target you are put back where you started.
void RequestTarDive();
std::string LastNote();             // what the last request did, for the menu

// Game thread, each frame (the player entity, or null).
void Tick(void* local_entity);

}  // namespace ds2coop::powers
