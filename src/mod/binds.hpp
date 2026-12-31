#pragma once
// F1 shows and hides the list of the mod's keys and controller buttons (the owner, 2026-12-31).
namespace ds2coop::binds {
void OnKey(int vk);  // window thread, no menu open
bool Visible();
void Draw();         // the drawing thread, inside a frame of ImGui
}  // namespace ds2coop::binds
