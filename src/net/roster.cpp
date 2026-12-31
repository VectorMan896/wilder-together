#include "net/roster.hpp"
#include "net/creatures.hpp"
#include "net/truckguns.hpp"
#include "net/hookline.hpp"
#include "net/hits.hpp"
#include "net/voicelines.hpp"
#include "net/decoys.hpp"
#include "net/watchers.hpp"
#include "net/grabs.hpp"
#include "net/specials.hpp"
#include "net/mules.hpp"
#include "net/party.hpp"
#include "net/rescue.hpp"
#include "net/shots.hpp"
#include "net/throws.hpp"
#include "net/markers.hpp"
#include "net/ordercargo.hpp"
#include "net/events.hpp"
#include "net/worn.hpp"

#include "net/backpack.hpp"
#include "net/cargo.hpp"
#include "net/dirt.hpp"
#include "net/enemies.hpp"
#include "net/gear.hpp"
#include "net/name.hpp"
#include "net/orders.hpp"
#include "net/pickups.hpp"
#include "net/pose.hpp"
#include "net/pulses.hpp"
#include "net/likes.hpp"
#include "net/music.hpp"
#include "net/repair.hpp"
#include "net/scenesteps.hpp"
#include "net/score.hpp"

namespace ds2coop::net {

std::vector<std::uint8_t> EncodeRoster(const Roster& r) {
    const std::size_t n = r.guests.size() > 3 ? 3 : r.guests.size();
    std::vector<std::uint8_t> out(kRosterHeader + n * kRosterEntry);
    out[0] = kMsgRoster;
    out[1] = r.you;
    out[2] = r.floor_guest;
    out[3] = r.max_guests;
    out[4] = static_cast<std::uint8_t>(n);
    for (int i = 0; i < 4; ++i) out[5 + i] = static_cast<std::uint8_t>(r.seq >> (8 * i));
    out[9] = static_cast<std::uint8_t>(r.host_hour), out[10] = static_cast<std::uint8_t>(r.host_hour >> 8);
    for (int i = 0; i < 4; ++i) out[11 + i] = static_cast<std::uint8_t>(r.world >> (8 * i));
    for (std::size_t i = 0; i < n; ++i) {
        std::uint8_t* e = out.data() + kRosterHeader + i * kRosterEntry;
        e[0] = r.guests[i].slot;
        e[1] = r.guests[i].flags;
        e[2] = static_cast<std::uint8_t>(r.guests[i].rtt_ms);
        e[3] = static_cast<std::uint8_t>(r.guests[i].rtt_ms >> 8);
    }
    return out;
}

bool DecodeRoster(std::span<const std::uint8_t> in, Roster* out) {
    if (in.size() < kRosterHeader || in[0] != kMsgRoster) return false;
    const std::size_t n = in[4];
    if (n > 3 || in.size() != kRosterHeader + n * kRosterEntry) return false;
    Roster r;
    r.you = in[1], r.floor_guest = in[2], r.max_guests = in[3];
    if (r.you < 1 || r.you > 3 || r.floor_guest > 3) return false;
    r.seq = 0;
    for (int i = 0; i < 4; ++i) r.seq |= static_cast<std::uint32_t>(in[5 + i]) << (8 * i);
    r.host_hour = static_cast<std::uint16_t>(in[9] | in[10] << 8);
    if (r.host_hour >= 2400 && r.host_hour != kRosterNoHour) return false;
    for (int i = 0; i < 4; ++i) r.world |= static_cast<std::uint32_t>(in[11 + i]) << (8 * i);
    if (!r.world) return false;
    unsigned seen = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint8_t* e = in.data() + kRosterHeader + i * kRosterEntry;
        if (e[0] < 1 || e[0] > 3 || (seen & (1u << e[0]))) return false;
        seen |= 1u << e[0];
        r.guests.push_back({e[0], e[1], static_cast<std::uint16_t>(e[2] | e[3] << 8)});
    }
    *out = std::move(r);
    return true;
}

bool Relayed(std::uint8_t type) {
    switch (type) {
        case kMsgPose:
        case kMsgPoseAnim:
        case kMsgGear:
        case kMsgCargo:
        case kMsgBackpack:
        case kMsgDirt:
        case kMsgPickups:
        case kMsgPulses:
        case kMsgShots:
        case kMsgHit:
        case kMsgLine:
        case kMsgThrow:
        case kMsgEvents:
        case kMsgParty:
        case kMsgMules:
        case kMsgHolograms:
        case kMsgRescue:
        case kMsgCreatures:
        case kMsgTruckGuns:
        case kMsgHooks:
        case kMsgWatchers:
        case kMsgGrabs:
        case kMsgSpecial:
        case kMsgMarkers:
        case kMsgOrderCargo:
        case kMsgOrders:
        case kMsgSceneSteps:
        case kMsgScore:
        case kMsgName:
        case kMsgEnemies:
        case kMsgRepair:
        case kMsgLikes:
        case kMsgLike:
        case kMsgMusic:
        case kMsgMeshes:
        case kMsgWorn:
            return true;
        default:
            return false;
    }
}

void StampOrigin(std::vector<std::uint8_t>* msg, int origin) {
    if (msg->size() >= kPoseSize && ((*msg)[0] == kMsgPose || (*msg)[0] == kMsgPoseAnim))
        (*msg)[2] = static_cast<std::uint8_t>(origin);
}

}  // namespace ds2coop::net
