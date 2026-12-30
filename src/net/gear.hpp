#pragma once
// The gear message: what a player wears and does that the partner's body should show (docs/link-protocol.md, type 3).
// The worn boots: the DSPlayerBootsComponent target block (32 bytes of plain values: suit variant, boots type left /
// right, durability, state, wear; docs/reverse-engineering.md) and the ModelControl hide bit 0 of slots 7..10. The
// hood: up or down, and its type. The Odradek: how many scans it has started (a counter, so a lost message loses no
// scan and a repeated one plays none twice). The look: the suit (EDSPlayerModelType) and the costume bytes the
// ModelControl applies (camouflage, hair colour, skeleton look).
//
//   [0] message type (3)  [1] flags (bit 0: boots, bit 1: hood, bit 2: Odradek, bit 3: look, bit 4: lights, bit 5: equipment,
//       bit 6: scan direction)
//   [2] hood (bit 0 up, bits 1..7 type; 0 without the hood flag)  [3] scans u8 (0 without the Odradek flag)
//   [4..7] sequence u32  [8..39] boots target block  [40] hide bits (bit i: slot 7 + i)
//   [41] the suit colour the sender picked (0 = by player number, 1..10: bodies::SuitColour + 1; protocol 43, 5 and up in 58)
//   [42] suit (0..8)  [43] camouflage (0..15)  [44] hair colour  [45] skeleton look
//   [46] the suit lights: bits 0..1 the suit strips, bits 2..3 the battery lights (each 0 normal, 1 yellow, 2 red,
//        3 green; 0 without the lights flag)  [47] zero
//   [48] the worn exoskeleton (EDSItemId, 0 = none)  [49] bit 0 the exoskeleton's light on, bit 1 the mask's light on,
//        bit 2 the mask's face shield open
//   [50] the exoskeleton's wear, [51] the mask's wear (of 255)   (48..51 are 0 without the equipment flag)
//   [52..53] the newest scan's direction: u16 yaw, atan2(y, x) in 1/65536 turns (0 without the scan direction flag)
//   [54..57] the equipment shown (Gear::equip_shown)  [58..59] the weapon id (EDSWeaponId, +0x20 of its definition) of
//   the tool in the player's hand, 0 = none (54..59 are 0 without the shown flag)
//   (42..45 are 0 without the look flag)                                                   60 bytes, little-endian
//
// Sent when it changes (at most kGearMinMs apart) and again every kGearRepeatMs, since packets can be lost; the
// receiver keeps the newest by sequence.
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace ds2coop::net {

inline constexpr std::uint8_t kMsgGear = 3;
inline constexpr std::size_t kGearSize = 60;
inline constexpr std::size_t kGearSize58 = 58;  // a previous build's (no tool weapon id): still decoded
inline constexpr std::size_t kGearSize54 = 54;  // a previous build's (no equipment shown): still decoded
inline constexpr std::size_t kGearSize52 = 52;  // a previous build's (no scan direction): still decoded
inline constexpr std::size_t kGearSize48 = 48;  // a previous build's (no equipment): still decoded
inline constexpr std::size_t kGearSizeOld = 42;  // a previous build's (no look): still decoded
inline constexpr std::uint64_t kGearMinMs = 250;
inline constexpr std::uint64_t kGearRepeatMs = 1000;

struct Gear {
    enum Flags : std::uint8_t {
        kHasBoots = 1, kHasHood = 2, kHasOdradek = 4, kHasLook = 8, kHasLights = 16, kHasEquip = 32, kHasScanDir = 64,
        kHasShown = 128
    };
    // Bits 0..18: EDSPlayerEquipmentEntityIndex 0..18 shown. Bits 24..30: the built-in tool of inventory weapon entry
    // 1..7 in the hand (24 the Strand, 25 BloodBoomerang, 26 Urination, 27 Dollman, 28..30 Magellan bombardments).
    // Bits 19..21 (protocol 24): which of the Strand's three parts the sender's own Strand shows (the owner,
    // 2026-12-14: one is the Strand in the hand, one aimed before a takedown, one stretched); bit 22: they are known
    // (the Strand is in the sender's hand). A copy shows the sender's parts, not its own player's.
    // Bit 23 (protocol 30): the sender is in the private room (the game's own state), whatever suit they try on there.
    static constexpr std::uint32_t kInRoom = 1u << 23;
    // Bit 31 (protocol 36): the sender's Odradek flashlight is on.
    static constexpr std::uint32_t kFlashlight = 1u << 31;
    // Protocol 37: while the flashlight is on (and no scan is aimed), scan_yaw carries where it points and byte 47
    // light_pitch its tilt in degrees (signed), so the copy's light points where its player aims, not where they face.
    static constexpr std::uint32_t kShownMask = 0xFFFFFFFFu;
    static constexpr int kToolShift = 24;
    static constexpr int kStrandPartShift = 19;
    static constexpr std::uint32_t kStrandPartsKnown = 1u << 22;
    enum Light : std::uint8_t { kNormal = 0, kYellow = 1, kRed = 2, kGreen = 3 };
    std::uint8_t flags = 0;
    std::uint32_t seq = 0;
    std::array<std::uint8_t, 32> boots{};
    std::uint8_t shoe_hide = 0;  // bits 0..3: slots 7..10
    bool hood_up = false;
    std::uint8_t hood_type = 0;  // below 128
    std::uint8_t scans = 0;      // wraps
    std::uint8_t suit = 0;       // EDSPlayerModelType: 0 Suit, 1 Porter, ... 8 (9 = none is not sent)
    std::uint8_t camo = 0;       // EDSPlayerCamouflageType, 15 = none
    std::uint8_t hair = 0;       // 1-based hair colour, 0 = none
    std::uint8_t skeleton = 0;   // the skeleton look (30 or 31; 0 = none)
    std::uint8_t suit_light = kNormal, battery_light = kNormal;  // Light
    std::uint8_t exo = 0;                                        // EDSItemId of the worn exoskeleton, 0 = none
    bool exo_light = false, mask_light = false, mask_open = false;
    std::uint8_t exo_wear = 0, mask_wear = 0;                    // of 255
    std::int8_t light_pitch = 0;                                 // degrees up (+) / down, with kFlashlight and kHasScanDir
    std::uint16_t scan_yaw = 0;  // where the newest scan went: atan2(y, x) in 1/65536 turns
    // Bit i: the player's equipment entity i (EDSPlayerEquipmentEntityIndex: 4 canteen, 11 cap, 12 glasses...) is
    // shown (its +0x366 and +0x367 set); bits 24..30: a built-in tool in the hand (kShownMask).
    std::uint32_t equip_shown = 0;
    // The weapon id of the tool in the player's hand (the Strand they see: not always inventory entry 1's), so the copy
    // makes the same one (issue #36). 0 = none. Only with kHasShown.
    std::uint16_t held_weapon = 0;
    static constexpr std::uint8_t kColours = 10;
    std::uint8_t colour = 0;  // the picked suit colour, byte 41 (bodies::PickedColour)

    // The content, without the sequence number.
    bool SameAs(const Gear& o) const {
        return flags == o.flags && boots == o.boots && shoe_hide == o.shoe_hide && hood_up == o.hood_up &&
               hood_type == o.hood_type && scans == o.scans && suit == o.suit && camo == o.camo && hair == o.hair &&
               skeleton == o.skeleton && suit_light == o.suit_light && battery_light == o.battery_light && exo == o.exo &&
               exo_light == o.exo_light && mask_light == o.mask_light && mask_open == o.mask_open && exo_wear == o.exo_wear && mask_wear == o.mask_wear &&
               scan_yaw == o.scan_yaw && equip_shown == o.equip_shown && held_weapon == o.held_weapon && colour == o.colour;
    }
};

void EncodeGear(const Gear& gear, std::uint8_t out[kGearSize]);
// Fields whose flag is off are encoded as 0. A hood type of 128 or more cannot be encoded: leave the hood flag off;
// nor a suit above 8 or a camouflage above 15: leave the look flag off.
// A 42-byte message (a previous build's, without the look) decodes too, and so do 48, 52, 54 and 58 bytes. False for a malformed message: wrong size or type, unknown flags or bits, nonzero padding, a field whose flag is off
// not 0.
bool DecodeGear(std::span<const std::uint8_t> in, Gear* out);

}  // namespace ds2coop::net
