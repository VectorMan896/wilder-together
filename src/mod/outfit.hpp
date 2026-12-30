#pragma once
#include <array>
#include <cstdint>

#include "mod/bodies_logic.hpp"
// The partner's body gets the local player's current suit (docs, "Creating an entity", seventeenth test). A player's
// suit (its "body variant" art parts) is not in the entity resource: DSPlayerStreamingControlComponent streams it in and
// installs it (0xE56660, state 2), and the game runs that only for the pad-0 player. A body made by CreateEntity has a
// one-part placeholder and draws nothing. This does what state 2 does, for the body, with the suit the local player has
// loaded: ModelControl 0xEB8020 (drops its outfit effects), Entity::SetArtParts 0x12F540, ModelControl 0xEB8100
// (variant), ModelControl+0x2E18 = the element's +0x38.

namespace ds2coop::game {

// Game thread, after the body is made and bound (and muted). Runs inside a PartnerScope with the player's slots saved
// and restored, then mutes the body's new parts. False (logged) if anything is missing; the body is left as it was.
// The body's own streaming component (+0x5700) then holds a reference to the suit (its +0x78, as the game's state 2
// does), so the suit stays loaded if the local player changes theirs; the body's removal releases it (0xE6F180).
bool DressLikePlayer(void* body, void* local);

// What a player looks like besides boots and hood: the suit (EDSPlayerModelType, the streaming component's +0x6C) and
// the costume bytes the ModelControl applies every frame (+0x2E08 camouflage, +0x2E30 hair colour, +0x2E20 the
// skeleton look as a float: 30 or 31).
struct Look {
    std::uint8_t suit = 9;  // 9: none
    std::uint8_t camo = 15;
    std::uint8_t hair = 0;
    std::uint8_t skeleton = 0;
};
// False if the components are not found, or while the player's suit is changing (streaming state not 0 or 3).
bool ReadLook(void* player, Look* out);
// Game thread, every frame while the body lives and the world is ready. A suit other than the body's is installed:
// from the local player's loaded one if they wear the same, else loaded through the body's own streaming component
// (state 0 and 2 of the game's update done by hand, without its global side effects: the CurrentModelType fact, the
// menu preview, DSPlayerLoadingModel), polled each frame, given up after 15 s (retried 30 s later). The costume
// bytes are written once the body wears that suit. Only what differs is written.
void ApplyLook(void* body, void* local, const Look& look, unsigned long long now_ms);
// A body is made or removed: forgets the pending load (the removal releases the component's references).
void ForgetLook();

// The suit's glowing lights. The local player's DSPlayerInventoryComponent update (0xE84C20, muted on the body) sets
// the colours on its ModelControl: +0x2BB0 the life colour Vec4 (the suit strips: blue, yellow or red with health),
// +0x2B30 the battery colour Vec4 (+0x2B50 its intensity); the ModelControl's PostUpdate (kept on the body) puts them
// on the parts' Incandescence_Color / _Intensity. The body's stay 0 (dark) otherwise. Game thread, every frame while
// the body lives and the world is ready: the body gets your colours (their brightness), in green when `guest` (the
// partner's state: `lights` from their gear message; without it, your colours as they are). The normal colour is the
// player's own: blue for P1 (the host), purple for P2 (the guest); yellow, red and green are the game's.
// The worn exoskeleton and the gear lights (docs, "The suit lights"): ModelControl +0x2DE8 the exoskeleton's item id
// (its art parts and a Lv2/Lv3 attachment entity, set by 0xEBB5B0), +0x2BA0 / +0x2BA4 the exoskeleton's and the
// mask's light (0 off, else on; the inventory update sets them: muted on the body), +0x2E70 / +0x2E6C their wear.
struct EquipLights {
    std::uint8_t exo = 0;
    bool exo_light = false, mask_light = false;
    bool mask_open = false;  // the oxygen mask's face shield (+0x2E5B): drinking, broken or out of power
    std::uint8_t exo_wear = 0, mask_wear = 0;  // of 255
};
bool ReadEquipLights(void* local, EquipLights* out);

struct BodyLights {
    bool partner = false;       // the body shows the partner (connected, not F10): their state below
    // The normal colour of the player the body shows (bodies_logic.hpp: slot 1 is purple on the host's screen, blue
    // on the guest's, as in the two-player mod; slot 2 / 3 the next players' colours: amber, teal).
    bodies::SuitColour colour = bodies::SuitColour::blue;
    bool tint_yours = false;    // no partner state (`partner` false): your lights, normal shown in `colour` (stand-ins)
    std::uint8_t suit = 0;      // net::Gear::Light
    std::uint8_t battery = 0;
    bool have_equip = false;  // `equip` is the partner's (else yours is copied)
    EquipLights equip;
};
void ApplySuitGlow(void* body, void* local, const BodyLights& lights, unsigned long long now_ms);
// A guest's own suit and battery lights in their player's colour instead of the game's blue (player 2 purple, player
// 3 amber: bodies::ColourOfPlayer, the colour their body has on the other screens), in the game's colour tables; blue
// puts the game's blue back. Every frame; cheap.
void TintOwnSuit(bodies::SuitColour own);
// The suit colour you picked (ds2coop.ini suit_colour, the Settings tab): 0 = by player number (bodies::PickedColour). Any thread.
void SetSuitChoice(std::uint8_t choice);
std::uint8_t SuitChoice();
// Game thread, every frame: keeps the body out of the player-only "compartment" shadow map (fitted around the local
// player, so the body's own meshes cast no shadow outside it): clears entity+0x22F on the body and its children with
// the game's setter whenever player code sets it again (docs/re/copy-shadow.md). Logs the flag and the shadow mask.
void KeepNormalShadows(void* body, void* local, unsigned long long now_ms);
// Which state the local player's lights are in (net::Gear::Light, by the nearest of the game's colours). False if
// the colour tables are not found.
bool ReadSuitLights(void* local, std::uint8_t* suit, std::uint8_t* battery);

// Worn boots. The boots are a child entity (equipment slot 5) whose DSPlayerBootsComponent update (0xF376B0, not
// muted) shows the boot parts named by a 32-byte target block at +0x70..+0x8F (plain values: +0x70 suit variant,
// +0x71/+0x72 boots type left / right, 0x48 = none, durability, state, wear). Only the equipment manager (0xF63F90,
// muted on the body) writes that block, so the body's stays "no boots". 0xF63F90 also sets the ModelControl hide
// bit 0 of slots 7..10: 8 and 10 follow the boots, 7 and 9 the suit variant.
struct BootsState {
    std::array<std::uint8_t, 32> target{};
    std::uint8_t shoe_hide = 0;  // bits 0..3: slots 7..10
};

// A player's worn boots. False if its boots component or ModelControl is not found.
bool ReadBoots(void* player, BootsState* out);

// Game thread, every frame while the body lives (after DressLikePlayer): shows `boots` on the body, writing only
// what differs. When the body wears the suit the boots were sent with (block byte 0 = the body's suit), the block and
// all four hide bits are used as they are; else they are fitted to the local player's suit (its suit byte and its
// slots 7 and 9). A block with a boots type above 0x48 ("none", assumed the highest) is not used. Plain stores, no
// engine calls.
void ApplyBoots(void* body, void* local, const BootsState& boots);

// The local player's own boots on the body (tests with no partner: F8, F10).
void SyncBoots(void* body, void* local);

}  // namespace ds2coop::game
