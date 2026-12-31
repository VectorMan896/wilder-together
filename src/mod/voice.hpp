#pragma once
// Sam's voice while you wear another character (the owner, 2026-12-24: "mute sam's random voice lines, grunts, other
// sounds when using other skins"). A line of the local player still runs, so answers to it come when they should; only its
// sound's volume is 0. Not in cutscenes nor the private room, nor the harmonica (a line too).
// Logs `[voice]`: each line, and each sound Sam's animations play, once, to name what is still heard; `[harmonica]`: whether one is
// on you, and when Sam whistles or plays it. docs/re/voice-lines.md.

namespace ds2coop::voice {

void Install();
void Tick(void* local_entity);  // game thread, each frame

}  // namespace ds2coop::voice
