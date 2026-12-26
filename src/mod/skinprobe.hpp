#pragma once
// Log only: what Sam's own body has that a worn character lacks (the owner, 2026-12-24: gear does not sit where it does
// on Sam, no footprints or sand trails, no blinking). `[sockets]` for each thing hung on Sam: where its socket is on Sam
// and where the same socket is on the character you wear, both seen from the nearest body joint. `[body]`: components one
// has and the other lacks, footstep events, and whether the face's joints move. docs/re/skin-gaps.md.

namespace ds2coop::skinprobe {

void Install();
void Tick(void* local_entity, unsigned long long now);  // game thread, each frame

}  // namespace ds2coop::skinprobe
