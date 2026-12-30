#include "mod/separate.hpp"

#include <cmath>
#include <string>

#include "mod/bodies_logic.hpp"
#include "mod/feed.hpp"
#include "mod/log.hpp"
#include "mod/puppet.hpp"
#include "mod/selfcheck.hpp"
#include "mod/session.hpp"
#include "mod/solo_area.hpp"
#include "mod/travel.hpp"

namespace ds2coop::separate {
namespace {

using Ms = unsigned long long;
constexpr double kFar = 100;   // m: farther than this you are asked whether to go to them
constexpr double kClose = 60;  // m: near enough to see whether their body is whole
constexpr Ms kLookMs = 5 * 60 * 1000;

struct Other {
    solo::Absence absence;
    Ms left = 0, back = 0;  // still to be checked
    Ms look = 0;            // back since: the question about their body is still to come
};
Other g_others[session::kMaxPlayers];

int SlotOf(int player) {
    const int me = session::MyPlayer();
    return me >= 0 ? bodies::SlotOfPlayer(player + 1, me + 1) : 0;
}

// Your own game: does the map say the same as the game's state Nirvana (bit 61), its own mark of these fights?
void CheckSignal(const game::GameState& world, Ms now) {
    static Ms s_since = 0;
    static bool s_map = false, s_state = false;
    const std::uint16_t area = game::CurrentArea();
    const bool map = solo::FightMap(area), state = (world.lo & (1ull << 61)) != 0;
    if (solo::Rematch(area, game::AreaReason()) || map != s_map || state != s_state || !world.known || world.loading || world.cutscene || area == net::kAreaUnknown) s_since = now;
    s_map = map, s_state = state;
    if ((map || state) && s_since && now - s_since > 10000)
        selfcheck::Auto("fight-signal", map == state, "you are on map %u, reason %u: a fight of your own by the map: %s, by the game's state: %s", area, game::AreaReason(), map ? "yes" : "no",
                        state ? "yes" : "no");
}

void Check(int player, Other& o, const session::PartyPeer& peer, double metres, Ms now) {
    const int slot = SlotOf(player);
    const std::string name = session::DisplayName(player);
    if (o.left && now - o.left > 5000) {
        o.left = 0;
        const bool body = puppet::HasBody(slot);
        if (o.absence.Away() && (peer.pose.flags & net::Pose::kElsewhere)) selfcheck::Auto("fight-away", !body, "%s is on map %u, their body here is %s", name.c_str(), peer.pose.area, body ? "STILL THERE" : "gone");
    }
    if (o.back && puppet::InRoom(slot)) o.back = now;  // the game hides gear in the private room
    if (o.back && now - o.back > 15000) {
        o.back = 0;
        if (metres >= 0) {
            const puppet::Dress d = puppet::DressOf(slot);
            const bool cargo = d.cargo > 0 || d.cargo_told == 0;
            selfcheck::Auto("fight-back", d.body && d.shown && d.apart < 5 && cargo, "%s is back, %.0f m from you: body %s, %.1f m from their place, %d of the %d piece(s) they carry", name.c_str(), metres,
                            !d.body ? "MISSING" : d.shown ? "shown" : "NOT shown", d.apart, d.cargo, d.cargo_told);
        }
    }
    if (o.look && !o.back) {
        if (now - o.look > kLookMs) o.look = 0;
        else if (metres >= 0 && metres < kClose) {
            o.look = 0;
            selfcheck::Ask("fight-back", "%s was away for a while. Look at them: are they whole, with their gear and cargo?", name.c_str());
        }
    }
}

}  // namespace

void Tick(void* local_entity, const game::GameState& world, Ms now) {
    CheckSignal(world, now);
    game::WorldTransform me{};
    const bool here = local_entity && world.known && !world.loading && !world.cutscene && game::GetWorldTransform(local_entity, &me);
    for (int p = 0; p < session::kMaxPlayers; ++p) {
        Other& o = g_others[p];
        if (p == session::MyPlayer() || !session::PlayerConnected(p)) {
            o = {};
            continue;
        }
        const session::PartyPeer peer = session::ReadParty(p);
        if (!here || !peer.pose_ms || now > peer.pose_ms + 1500) {  // seen again after your own load or scene
            for (Ms* t : {&o.left, &o.back}) if (*t) *t = now;
            continue;
        }
        const double metres = !(peer.pose.flags & net::Pose::kHasEntity) ? -1  // on another map
                                                                          : std::hypot(peer.pose.pos[0] - me.pos[0], peer.pose.pos[1] - me.pos[1], peer.pose.pos[2] - me.pos[2]);
        const std::string name = session::DisplayName(p);
        switch (o.absence.See(peer.pose, now)) {
            case solo::Absence::Now::left:
                LOG("[solo] %s is away on map %u", name.c_str(), peer.pose.area);
                feed::Post(solo::FightMap(peer.pose.area) ? "%s is in a fight of their own" : "%s is in a place of their own", name.c_str());
                o.left = now, o.back = o.look = 0;
                break;
            case solo::Absence::Now::back: {
                feed::Post("%s is back", name.c_str());
                o.left = 0, o.back = o.look = now;
                // Not while you are away yourself.
                const bool ask = (metres < 0 || metres > kFar) && !solo::OwnPlace(game::CurrentArea()) && solo::FromState(world.lo, world.hi) == solo::Mode::shared;
                const std::string where = metres < 0 ? ", on the other continent" : ", " + std::to_string(static_cast<int>(metres)) + " m away";
                const bool asked = ask && travel::Ask(p, name + " is back" + where + ". Go to them?", now);
                LOG("[solo] %s is back on map %u, %.0f m from you (-1: on another map): %s", name.c_str(), peer.pose.area, metres, asked ? "you are asked whether to go to them" : "you are not asked");
                break;
            }
            case solo::Absence::Now::nothing: break;
        }
        Check(p, o, peer, metres, now);
    }
}

}  // namespace ds2coop::separate
