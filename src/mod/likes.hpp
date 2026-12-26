#pragma once
// Likes between players (docs/re/likes.md): the board in the co-op menu with everyone's likes and porter levels, and the
// key that gives the player next to you a like, a real one in their own save.
#include <cstdint>
#include <string>

namespace ds2coop::likes {

// Start-up thread. `key`: like_key of ds2coop.ini, a name OverlayKeyCode knows, or "off".
void Install(const std::string& key);
// The window's thread: a key went down in the game (not a repeat).
void OnKey(int vk);
int Key();  // like_key; 0: off
// Game thread, every frame. `ready`: a character in a loaded world. `playing`: also not in a cutscene.
void Tick(bool ready, bool playing, std::uint64_t now);
// The render thread, in the co-op menu.
void Draw(float wrap);

// Frame thread. The likes of a building or a sign, by its record's id (docs/re/likes.md). False: no record, or its lock is held.
bool ReadRecord(std::uint32_t id, std::int32_t* all, std::int32_t* others = nullptr);
bool AddToRecord(std::uint32_t id, std::int32_t add);  // as likes from other players

}  // namespace ds2coop::likes
