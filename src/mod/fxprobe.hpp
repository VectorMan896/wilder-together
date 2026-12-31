#pragma once
// Named effects: a log-only probe (docs/re/teleport-and-tar.md). Once per body or coffin board it lists the effects the
// game can start on it by name, and while a coffin board is near it logs its action, its hide stage and which of its tar
// or water effects run, on each change. It answers which effects a player's body has for a tar dive. Reads only.
// While a cutscene plays it also logs each effect the game starts, with who it is on (Install).

namespace ds2coop::fxprobe {

// Start-up thread, before hooks::EnableAll.
void Install();
bool AddHooked();  // component_add is hooked: looksonly.cpp leaves parts out there

// Game thread: an entity just built near you (castload's look). Only its address is kept.
void NoteEntity(void* entity);

// Frame thread, each frame (the player entity, or null).
void Tick(void* local_entity, unsigned long long now_ms);

}  // namespace ds2coop::fxprobe
