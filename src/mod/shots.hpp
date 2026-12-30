#pragma once
// Gun shots between players (issue #7; docs/re/gun-shots.md). Each of your bullets (seen by the shot probe's
// add-a-bullet hook) goes to the other players (net/shots.hpp); their games fire the same bullet from your copy
// (shots.cpp Replay): tracer and hits run by the game, optional local audio cue.
#include "net/shots.hpp"
#include <cstdint>

namespace ds2coop::shots {

void EnableAudio(bool enabled);

// Any thread (the game's bullet threads): one of your bullets was added; `record` is the 0x120-byte record.
void OnYourBullet(const void* record);
// True on the thread while it fires a partner's bullet (the add-a-bullet hook must not send it back).
bool Replaying();
// A bullet's record as the others are told it; false if it cannot be read.
bool ReadShot(const void* record, net::Shot* out);
// Game thread: fires a partner's bullet here out of `weapon`, with its muzzle effect and sound; `shooter` is the entity it is from. kFired, or
// why not.
inline constexpr char kFired[] = "fired from their copy";
const char* FireFrom(const net::Shot& s, void* shooter, void* weapon);
// Game thread: the muzzle effect and the fire sound of gun `gun` on the copy in body slot `slot`. False without such a gun.
bool FireEffects(int slot, std::uint16_t gun);
// Game thread, each frame: the other players' bullets received.
void Tick(unsigned long long now_ms);

}  // namespace ds2coop::shots
