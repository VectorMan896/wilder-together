#pragma once
// Gun shots on the copies (issue #7, docs/re/gun-shots.md), step 1: a log-only probe on the engine's RangedWeaponMode
// MsgRequestWeaponFire handler (0x8EA590). It logs who asks to fire: the weapon mode, the object at its +0x30 (its
// entity, if the engine's component layout holds), and whether that is one of your own weapons (your inventory's
// weapon entries). This confirms where the shooter's side can catch "you fired". Reads only; capped.

namespace ds2coop::shotprobe {

// Start-up thread, before hooks::EnableAll.
void Install();
// Game thread, with each gear read: the weapon id the local player holds (0 none), to label its bullets.
void NoteHeld(unsigned short weapon_id, void* local_entity);

}  // namespace ds2coop::shotprobe
