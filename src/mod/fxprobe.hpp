#pragma once
// Named effects: a log-only probe (docs/re/teleport-and-tar.md). Once per body or coffin board it lists the effects the
// game can start on it by name, and while a coffin board is near it logs its action, its hide stage and which of its tar
// or water effects run, on each change. It answers which effects a player's body has for a tar dive. Reads only.

namespace ds2coop::fxprobe {

// Game thread: an entity just built near you (castload's look). Only its address is kept.
void* Board();  // a coffin board that is loaded, or null; game thread. Its tar effects can be borrowed (powervisual.cpp)
void NoteEntity(void* entity);

// Frame thread, each frame (the player entity, or null).
void Tick(void* local_entity, unsigned long long now_ms);

}  // namespace ds2coop::fxprobe
