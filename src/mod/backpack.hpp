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
// A new body: forget what was applied to the last one.
void ForgetBackpack();
// The battery chargers' and balancers' glow on the body's backpack: DSBackpackComponent +0x57D0 colour (r, g, b, b) and
// +0x57E0 intensity (and their twins +0x5600 / +0x5610), which the backpack's own rebuild (kept on the body) puts on
// the option parts every frame. The local player's inventory update writes them (muted on the body). Game thread.
void SetBackpackLight(void* body, const float colour[4]);

}  // namespace ds2coop::game
