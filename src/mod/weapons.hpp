#pragma once
// The partner's guns on their body (docs/re/partner-weapons.md). Their guns come in the cargo message as pieces in the
// weapon slots (10 MainWeapon, 11 Handgun) and the body already gets display copies of them; nothing makes those
// visible, because a carried gun's DSWeaponEntity is made and placed only by the player's inventory update, which is
// muted on the body. Here, like the game's own player copy (the Akukan copy, 0xEE5560): one DSWeaponEntity per such
// piece, made by its weapon id, its user the body, hung on the body's backpack (or its holster helper) or put in its
// hand, as the piece's flags say (kCargoInHand, kCargoWeaponHidden).
#include <cstdint>

#include "net/cargo.hpp"

namespace ds2coop::game {

// Game thread, every frame after ShowCargo: makes, places and removes the body's guns to match the shown pieces.
void ApplyWeapons(void* body, unsigned long long now_ms);
// The body's guns are let go: remove = true takes them out of the world (the copies went, the body stays: a cutscene),
// false only forgets them (the body is being removed, or was: they go with it as its children).
void ForgetWeapons(bool remove);
// The gun made for body `slot` (1..3) by weapon id, or null (shots.cpp plays a partner's shot on it).
void* BodyGun(int slot, std::uint16_t id);
// The weapon entity in your hand, or null.
void* HeldWeapon(void* player);
// The built-in tools (inventory weapon entries 1..7: the Strand first) the player holds in a hand: bit i - 1 for entry
// i. The same test as a gun in the hand (its mover on the definition's hand helper), and the tool shown.
std::uint32_t ToolsInHand(void* player);
// Which of the player's Strand parts are visible (bit k: child k of the tool entity), while the Strand is in their
// hand; false otherwise.
bool StrandParts(void* player, std::uint32_t* parts);
// Q5 probe (the gear wheel): the player manager's list (who is pad 0 first, their entity and inventory) against the
// local player, logged when it changes (at most once a second, 40 lines). Game thread.
void LogPlayerList(unsigned long long now);
// The body's own built-in tools of `which` (bit i - 1 for entry i) put in its hand and shown, or hidden, as `in_hand`
// says (issue #11: the Strand). The body's inventory and player state code, which do it for the player, are muted.
// `held_id`: the weapon id of the tool the player holds (HeldWeaponId; the gear message carries it), 0 = not known.
// When it differs from the body's own entry, the body's own is put away and one made from it is used.
// `strand_parts`: the partner's Strand parts to show (bit k: child k), or ~0u when not known (an older build).
void ApplyTools(void* body, std::uint32_t in_hand, std::uint32_t which, std::uint16_t held_id,
                std::uint32_t strand_parts = ~0u);
// The weapon id of what `player` holds and sees in a hand (a DSWeaponEntity on them, visible, on its hand helper), 0 if
// none. 2026-12-11: the Strand you see is not your inventory entry 1 (whose parts are never visible).
std::uint16_t HeldWeaponId(void* player);
// Log only: the climbing anchor in your hand, each time its aim changes (docs/re/anchor-rope.md). Frame thread.
void LogAnchorAim(void* player);
// The local player's weapon flags per carried record (kCargoInHand, kCargoWeaponHidden), from its inventory's weapon
// entries: ORed into `flags[i]` for records[i]. Also logs the entries when they change (a read-only probe).
void ReadWeaponFlags(void* player, const void* const* records, std::uint8_t* flags, std::size_t count,
                     unsigned long long now_ms);

}  // namespace ds2coop::game
