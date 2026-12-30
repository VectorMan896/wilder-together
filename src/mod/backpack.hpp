#pragma once
// The backpack's look (docs/reverse-engineering.md, "The backpack"): its options and pouches, patches, the two
// accessories, colour and rain cover, read from the player's DSBackpackComponent (found through the equipment manager,
// DSPlayerEquipmentManageComponent +0xB50) and given to the body's own backpack, which rebuilds what changed.
#include "net/backpack.hpp"

namespace ds2coop::game {

// Game thread: the player's backpack look. Reads only (under the backpack entity's lock). False if not found.
bool ReadBackpack(void* player, net::Backpack* out);
// Game thread, every frame: gives `look` to the body's backpack when it differs from what the body shows (checked
// again at most every 500 ms, so a change the game makes itself, like rain on the cover, is put back). Cells whose
// option the game does not have loaded are left empty. Inside a PartnerScope, with the player slots saved and
// restored, under the backpack entity's lock.
void ApplyBackpack(void* body, const net::Backpack& look, unsigned long long now);
// Public #53 (docs/re/backpack-drop.md): the carrier node of a backpack its player took off, or null while it is on
// them. The game takes that node out of the player's tree, so its cargo is no longer among what they carry.
const void* DetachedBackpackNode(void* player);
// Game thread, every frame: stands the body's own backpack where its player put theirs down (`down`), or hangs it on
// the body's back again. It stays the body's child: hidden and removed with it. Inside a PartnerScope, under its lock.
void PlaceBackpack(void* body, const net::BackpackPlace& at, bool down, unsigned long long now);
// A new body: forget what was applied to the last one.
void ForgetBackpack();
// The battery chargers' and balancers' glow on the body's backpack: DSBackpackComponent +0x57D0 colour (r, g, b, b) and
// +0x57E0 intensity (and their twins +0x5600 / +0x5610), which the backpack's own rebuild (kept on the body) puts on
// the option parts every frame. The local player's inventory update writes them (muted on the body). Game thread.
void SetBackpackLight(void* body, const float colour[4]);
// Public #53, log only (docs/re/backpack-drop.md): whether your backpack hangs on you (entity +0x80 parent), its mover
// (+0xC0) and, while off, where it is. Every 250 ms; a line when the parent or mover changes, or it moves 0.5 m off you.
void LogBackpackPlace(void* player, unsigned long long now);

}  // namespace ds2coop::game
