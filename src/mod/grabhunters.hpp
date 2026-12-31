#pragma once
// A player a BT caught stands in a tar puddle, and hunters come out of it to hold them (docs/re/grab-hunters.md). They are in that
// player's game only. Yours are told to the others, who see pictures of them (looksonly.hpp). Dev edition.
namespace ds2coop::grabhunters {

void NoteEntity(void* entity);  // game thread: an entity the game just built
void Tick(void* local_entity, bool loading, unsigned long long now);  // game thread, each frame
bool IsOurs(const void* entity);  // game thread: a picture made here

}  // namespace ds2coop::grabhunters
