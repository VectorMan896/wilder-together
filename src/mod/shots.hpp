#pragma once
// Gun shots between players (issue #7; docs/re/gun-shots.md). Each of your bullets (seen by the shot probe's
// add-a-bullet hook) goes to the other players (net/shots.hpp); their games fire the same bullet from your copy
// (shots.cpp Replay): tracer and hits run by the game, optional local audio cue.
namespace ds2coop::shots {

void EnableAudio(bool enabled);

// Any thread (the game's bullet threads): one of your bullets was added; `record` is the 0x120-byte record.
void OnYourBullet(const void* record);
// True on the thread while it fires a partner's bullet (the add-a-bullet hook must not send it back).
bool Replaying();
// Game thread, each frame: the other players' bullets received.
void Tick(unsigned long long now_ms);

}  // namespace ds2coop::shots
