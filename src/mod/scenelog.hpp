#pragma once
// Room scenes and dirt (issues #27, #16), a log-only probe (docs/re/room-scenes.md).
// 1. [scene]: the game-state bits of scenes, by name (EDSGameStateForScript: 3 PrivateRoom, 6 Cutscene,
//    7 CutsceneGameContentInvisible, 19 Movie, 20 InGameCutscene, 21 InGameCutsceneContentInvisible, 22 InGameActing,
//    38 StayPrivateRoom), and while any is on, once a second: how many of your animation values changed, the bools
//    that rose, how far you moved, your suit and dirt. Movie = a pre-recorded video; animation values that change =
//    the engine animates your own character (then the copy could play it too).
// 2. [stain]: the paint brushes that land on your suit (paint_sphere 0xEADB60 on your DSPlayerMeshPaintComponent),
//    counted per type every 10 s, and the full record of your strongest stain, to see why the dirt sync sends almost
//    nothing while you look dirty (its records fade; the painted look may not).

namespace ds2coop::scenelog {

// Start-up thread, before hooks::EnableAll.
void Install();
// Game thread, each frame.
void Tick(void* entity, unsigned long long now_ms);

}  // namespace ds2coop::scenelog
