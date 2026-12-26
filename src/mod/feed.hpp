#pragma once
// Short messages in the game's own info log, the feed at the left of the screen where the game reports cargo,
// enemies and the like (docs/re/info-log-feed.md). The text goes through the game's script export ShowInfoLogDirect,
// so it looks and sounds like the game's own lines. feed=1 shows the co-op events (players joining and leaving, a
// partner's knock-out or alarm reaching this world, a feature turned off by a fault); feed_debug=1 adds test lines.

namespace ds2coop::feed {

// Start-up thread. False (logged) if the address is missing: Post then only logs.
bool Install(bool on, bool debug);
// Any thread: a line for the feed (printf format; cut to 120 characters). Shown on the game thread's next frame with
// a character in the world; at most 16 wait, the oldest are dropped.
void Post(const char* fmt, ...);
// The same, only with feed_debug=1.
void Debug(const char* fmt, ...);
// Game thread, every frame. `in_world`: the local character exists (the HUD is up).
void Tick(bool in_world);

}  // namespace ds2coop::feed
