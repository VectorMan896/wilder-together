#pragma once
// A worn character's face moves with Sam's (the owner, 2026-12-27). A face is its own model, moved only by facial clips the
// body's facial rig manager plays on it (0x33A9B0); the characters we wear have none, so their faces never moved. Each clip
// the game plays on Sam's face (yours, or a partner's copy) is played on the character's own face too, at the next frame's
// start, so each face shows it through its own rig. A clip the face refuses, a face that is missing or a fault turns this off
// for that character. Nothing is added to the character. Logs `[face]`. docs/re/skin-gaps.md, "Faces on worn characters".

namespace ds2coop::faces {

void Install();
void Tick(void* local_entity);  // game thread, each frame, after the worn characters are placed

}  // namespace ds2coop::faces
