#pragma once
// A hit on a player, seen by the others: the blood or sparks and the sound their own game made, at the same place on their copy
// (docs/re/partner-hits.md). The same for what a player's own blow strikes: the thud on a MULE. For show only: no damage, no stagger. Dev edition until it has been seen in the game.

namespace ds2coop::partnerhits {

void Install();  // start-up thread, before hooks::EnableAll
// Game thread, each frame. Alone, your own hits are shown on the F8 body.
void Tick(void* local_entity, unsigned long long now);

}  // namespace ds2coop::partnerhits
