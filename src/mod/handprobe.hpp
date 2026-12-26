#pragma once
// What puts a tool in your hand (issue #24; also #8, #11), a log-only probe (docs/re/three-player-bugs.md, "Ladder
// on urinating"). Choosing "urinate" in the opening quest equips a ladder or an anchor for some players: something
// attaches the wrong tool. Every attach (equip_attach_helper 0x1DD6E20) whose parent is your player entity is logged
// with the weapon id, helper and resource GUIDs, hand match and calling code (8 return addresses
// as DS2.exe offsets), so the log names the code that picked the tool.

#include <cstdint>

#include "net/pulses.hpp"

namespace ds2coop::handprobe {

// Start-up thread, before hooks::EnableAll.
void Install();
// Game thread, each frame: your player entity (or null), for the attach hook and the quake probe on other threads.
void NoteYou(void* entity);
// Any thread: the entity last noted.
void* You();
// Game thread, each frame while a session runs: the animation bools that rose this frame (frame.cpp's pulse set) on
// `hash`'s table. Kept 3 s; when a weapon reaches your hand, those from 3 s before to 3 s after are logged (issue #8:
// which animation breaks the gun case open, to check it reaches the copies).
void NoteRises(const net::PulseSet& rises, std::uint32_t hash, unsigned long long now_ms);

}  // namespace ds2coop::handprobe
