#pragma once
// Watchers (public #45, docs/re/watchers.md): each game tells the others which stand near its player, compares, and one that died in
// one world dies in all of them.
namespace ds2coop::watchers {
void Tick(void* local_entity, unsigned long long now);  // game thread, each frame
}  // namespace ds2coop::watchers
