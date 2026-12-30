#pragma once

// The game's own chiral cat floating beside you (docs/re/companions-and-pets.md). Dev edition, a first test: only in your game,
// nothing is sent and nothing is saved.
namespace ds2coop::petcat {
bool Wanted();
void SetWanted(bool on);  // any thread
void Tick(void* local_entity, bool loading, unsigned long long now);  // game thread, each frame
}  // namespace ds2coop::petcat
