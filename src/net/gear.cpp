#include "net/gear.hpp"

#include <cstring>

namespace ds2coop::net {

void EncodeGear(const Gear& gear, std::uint8_t out[kGearSize]) {
    std::memset(out, 0, kGearSize);
    out[0] = kMsgGear;
    out[1] = gear.flags;
    if (gear.flags & Gear::kHasHood) out[2] = static_cast<std::uint8_t>((gear.hood_up ? 1 : 0) | (gear.hood_type << 1));
    if (gear.flags & Gear::kHasOdradek) out[3] = gear.scans;
    for (int i = 0; i < 4; ++i) out[4 + i] = static_cast<std::uint8_t>(gear.seq >> (8 * i));
    std::memcpy(out + 8, gear.boots.data(), gear.boots.size());
    out[40] = gear.shoe_hide;
    out[41] = gear.colour;
    if (gear.flags & Gear::kHasLook) {
        out[42] = gear.suit;
        out[43] = gear.camo;
        out[44] = gear.hair;
        out[45] = gear.skeleton;
    }
    if (gear.flags & Gear::kHasEquip) {
        out[48] = gear.exo;
        out[49] = static_cast<std::uint8_t>((gear.exo_light ? 1 : 0) | (gear.mask_light ? 2 : 0) | (gear.mask_open ? 4 : 0));
        out[50] = gear.exo_wear;
        out[51] = gear.mask_wear;
    }
    if (gear.flags & Gear::kHasScanDir) out[52] = static_cast<std::uint8_t>(gear.scan_yaw), out[53] = static_cast<std::uint8_t>(gear.scan_yaw >> 8);
    if (gear.flags & Gear::kHasShown)
        for (int i = 0; i < 4; ++i) out[54 + i] = static_cast<std::uint8_t>((gear.equip_shown & Gear::kShownMask) >> (8 * i));
    if (gear.flags & Gear::kHasShown) out[58] = static_cast<std::uint8_t>(gear.held_weapon), out[59] = static_cast<std::uint8_t>(gear.held_weapon >> 8);
    if ((gear.flags & Gear::kHasScanDir) && (gear.flags & Gear::kHasShown) && (gear.equip_shown & Gear::kFlashlight))
        out[47] = static_cast<std::uint8_t>(gear.light_pitch);
    if (gear.flags & Gear::kHasLights) out[46] = static_cast<std::uint8_t>((gear.suit_light & 3) | (gear.battery_light & 3) << 2);
}

bool DecodeGear(std::span<const std::uint8_t> in, Gear* out) {
    if ((in.size() != kGearSize && in.size() != kGearSize58 && in.size() != kGearSize54 && in.size() != kGearSize52 && in.size() != kGearSize48 &&
         in.size() != kGearSizeOld) ||
        in[0] != kMsgGear)
        return false;
    if (in.size() != kGearSize) {  // a previous build's: no equipment shown (scan direction, equipment, look); its
                                   // bytes read as zero
        std::uint8_t full[kGearSize] = {};
        std::memcpy(full, in.data(), in.size());
        if ((in.size() < kGearSize58 && (full[1] & Gear::kHasShown)) || (in.size() < kGearSize54 && (full[1] & Gear::kHasScanDir)) ||
            (in.size() < kGearSize52 && (full[1] & Gear::kHasEquip)) ||
            (in.size() == kGearSizeOld && (full[1] & Gear::kHasLook)))
            return false;
        return DecodeGear(std::span<const std::uint8_t>(full, kGearSize), out);
    }
    constexpr std::uint8_t kKnown = Gear::kHasBoots | Gear::kHasHood | Gear::kHasOdradek | Gear::kHasLook |
                                    Gear::kHasLights | Gear::kHasEquip | Gear::kHasScanDir | Gear::kHasShown;
    if (!(in[1] & Gear::kHasScanDir) && (in[52] || in[53])) return false;
    std::uint32_t shown = 0;
    for (int i = 0; i < 4; ++i) shown |= std::uint32_t{in[54 + i]} << (8 * i);
    if ((!(in[1] & Gear::kHasShown) && shown) || (shown & ~Gear::kShownMask)) return false;
    if (!(in[1] & Gear::kHasShown) && (in[58] || in[59])) return false;
    const bool pitch = (in[1] & Gear::kHasScanDir) && (shown & Gear::kFlashlight);
    if ((in[1] & ~kKnown) || (in[40] & ~0x0F) || in[41] > Gear::kColours || (in[46] & ~0x0F) || (in[47] && !pitch)) return false;
    if (!(in[1] & Gear::kHasLights) && in[46]) return false;
    if (in[49] & ~7) return false;
    if (!(in[1] & Gear::kHasEquip) && (in[48] || in[49] || in[50] || in[51])) return false;
    if (in[1] & Gear::kHasLook) {
        if (in[42] > 8 || in[43] > 15) return false;
    } else if (in[42] || in[43] || in[44] || in[45]) {
        return false;
    }
    if ((!(in[1] & Gear::kHasHood) && in[2]) || (!(in[1] & Gear::kHasOdradek) && in[3])) return false;
    Gear g;
    g.flags = in[1];
    g.hood_up = (in[2] & 1) != 0;
    g.hood_type = static_cast<std::uint8_t>(in[2] >> 1);
    g.scans = in[3];
    for (int i = 0; i < 4; ++i) g.seq |= std::uint32_t{in[4 + i]} << (8 * i);
    std::memcpy(g.boots.data(), in.data() + 8, g.boots.size());
    g.shoe_hide = in[40];
    g.colour = in[41];
    g.suit = in[42], g.camo = in[43], g.hair = in[44], g.skeleton = in[45];
    g.suit_light = in[46] & 3, g.battery_light = (in[46] >> 2) & 3;
    g.exo = in[48], g.exo_light = (in[49] & 1) != 0, g.mask_light = (in[49] & 2) != 0, g.mask_open = (in[49] & 4) != 0;
    g.exo_wear = in[50], g.mask_wear = in[51];
    g.scan_yaw = static_cast<std::uint16_t>(in[52] | in[53] << 8);
    g.equip_shown = shown;
    g.held_weapon = static_cast<std::uint16_t>(in[58] | in[59] << 8);
    g.light_pitch = static_cast<std::int8_t>(in[47]);
    *out = g;
    return true;
}

}  // namespace ds2coop::net
