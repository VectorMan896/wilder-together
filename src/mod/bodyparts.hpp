#pragma once
// "Sam's parts" menu tab (the owner, 2026-12-22: "list everything you have for the character with a toggle and box with
// name next to it. ill check what each thing is"). Every entity hung on your player and every mesh switch inside each,
// each with a shown box and a name the owner types. Names are saved in ds2coop-parts-names.txt beside the game, keyed by
// the part's resource GUID (and "#switch" for a mesh), so they carry over runs and can be read into
// docs/re/player-parts.md.

namespace ds2coop::bodyparts {

// Hidden for now (the owner, 2026-12-25), and its list is not made then. Set true to have it back.
inline constexpr bool kShowTab = false;

// Game thread, each frame: builds the list when asked and keeps the hidden ones hidden.
void Tick(void* local_entity);
// Menu (render thread): the tab's contents.
void Draw(float wrap);
const char* SlotName(int slot);  // an equipment slot, 0..18

}  // namespace ds2coop::bodyparts
