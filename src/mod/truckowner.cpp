#include "mod/truckowner.hpp"

#include "mod/game.hpp"
#include "mod/log.hpp"
#include "mod/session.hpp"
#include "mod/visit.hpp"

namespace ds2coop::truckowner {
namespace {
constexpr std::uint64_t kEveryMs = 250, kAfterMs = 1000;

Wheels g_wheels;                       // host
std::array<net::WheelSay, 4> g_said;   // host: the newest of each guest
Names g_names;                         // host
bool g_loaded = false;                 // the counters are to be read again once the world stands
Names::Next g_mine{};                  // guest: how far the game had counted when this copy of the world came
bool g_mine_known = false, g_mine_due = false, g_loads = false;
std::uint32_t g_seq = 0;               // sent
std::uint64_t g_sent = 0, g_last = 0;  // last sent; last time there was something to say
net::WheelWord g_word;                 // guest: the host's newest
std::uint64_t g_word_ms = 0;
std::array<std::uint8_t, 4> g_logged{net::kWheelNobody, net::kWheelNobody, net::kWheelNobody, net::kWheelNobody};
constexpr std::array<std::uint8_t, 4> kNobody{net::kWheelNobody, net::kWheelNobody, net::kWheelNobody, net::kWheelNobody};
}  // namespace

std::uint64_t Name(std::uint64_t id) {
    const int me = session::MyPlayer();
    if (!id || me <= 0) return me < 0 ? 0 : id;
    return !g_mine_known ? 0 : Names::Before(g_mine, id) ? id : Names::MadeBy(me, id);
}

bool New(std::uint64_t name) {
    if (session::MyPlayer() > 0) return name >> 41 & 7;
    for (int p = 1; p < session::kMaxPlayers; ++p)
        if (name && session::PlayerConnected(p) && g_names.New(p, name)) return true;
    return false;
}

void Loads() { g_mine_known = false, g_loads = true; }
bool Waits() { return g_loads && session::MyPlayer() > 0; }
void Arrived() { g_mine_known = false, g_mine_due = g_loads = true; }

void Count() {
    if (!g_mine_due || !game::NextVehicleNumbers(&g_mine)) return;
    g_mine_due = g_loads = false, g_mine_known = true;
    LOG("[truck] this copy of the world: the next vehicles made here are number %llu %llu %llu %llu", static_cast<unsigned long long>(g_mine[0]),
        static_cast<unsigned long long>(g_mine[1]), static_cast<unsigned long long>(g_mine[2]), static_cast<unsigned long long>(g_mine[3]));
}

void Reset() {
    g_wheels = {}, g_said = {}, g_names.Forget();
    g_word = {}, g_word_ms = 0;
}

void WorldGone() {
    g_wheels = {}, g_said = {}, g_names.Loaded();
    g_word = {}, g_word_ms = 0;
    g_loaded = true;
}

// The load puts the counters back to those of its save, some time after it was asked for: only once the world stands are they right.
void AfterLoad() {
    if (Names::Next next; g_loaded && game::NextVehicleNumbers(&next)) g_loaded = false, g_names.Rolled(next);
}

void Copied(int player, const Names::Next& next) {
    g_names.Copied(player, next);
    LOG("[truck] guest %d gets the world as it is: the next vehicles here are number %llu %llu %llu %llu", player, static_cast<unsigned long long>(next[0]),
        static_cast<unsigned long long>(next[1]), static_cast<unsigned long long>(next[2]), static_cast<unsigned long long>(next[3]));
}

std::array<std::uint8_t, 4> Tick(net::WheelSay mine, void (*check)(int, const net::WheelSay&, bool), std::uint64_t now) {
    const session::WheelMail mail = session::TakeWheels();
    const int me = session::MyPlayer();
    const std::uint32_t world = session::World();
    if (!session::Active() || !session::PartnerConnected() || me < 0 || !world || (me > 0 && !visit::Here())) return Reset(), kNobody;
    mine.world = world;
    std::array<std::uint8_t, 4> drivers = kNobody;
    if (me == 0) {
        for (const auto& [player, say] : mail.said) {
            net::WheelSay& was = g_said[player];
            if (say.world != world || (was.world == world && static_cast<std::int32_t>(say.seq - was.seq) <= 0)) continue;
            const std::uint64_t name = g_names.Of(player, say, now);
            if (say.state != net::WheelState::none && (was.state == net::WheelState::none || was.id != say.id || was.of != say.of)) {
                LOG("[truck] guest %d is in %016llX%s: named %016llX", player, static_cast<unsigned long long>(say.id), say.of ? ", shown there for another player" : "",
                    static_cast<unsigned long long>(name));
                if (!say.of) check(player, say, g_names.Shared(player, say.id));
            }
            was = say;
            g_wheels.Say(player, say.state, name, now);
        }
        for (int p = 1; p < 4; ++p)
            if (!session::PlayerConnected(p)) g_wheels.Leave(p), g_said[p] = {}, g_names.Leave(p);
        g_wheels.Say(0, mine.state, g_names.Of(0, mine, now), now);
        drivers = g_wheels.Drivers(now);
        for (const net::WheelSay& s : g_said)
            if (s.state != net::WheelState::none) g_last = now;
    } else {
        for (const net::WheelWord& w : mail.words)
            if (w.world == world && (!g_word_ms || g_word.world != world || static_cast<std::int32_t>(w.seq - g_word.seq) > 0)) g_word = w, g_word_ms = now;
        if (g_word_ms && g_word.world == world && now - g_word_ms <= Wheels::kSilentMs) drivers = g_word.driver;
        else g_word_ms = 0;  // a host that started again counts from the beginning
        if (mine.state != net::WheelState::none) g_last = now;
    }
    if (g_last && now - g_last <= kAfterMs && now - g_sent >= kEveryMs) {
        g_sent = now, ++g_seq;
        if (me > 0) {
            mine.seq = g_seq;
            session::SendWheel(0, net::EncodeWheelSay(mine));
        } else {
            const auto word = net::EncodeWheelWord({world, g_seq, drivers});
            for (int p = 1; p < 4; ++p)
                if (session::PlayerConnected(p)) session::SendWheel(p, word);
        }
    }
    if (drivers != g_logged)
        LOG("[truck] who drives the truck each player is in (255: nobody or not decided): %u %u %u %u", drivers[0], drivers[1], drivers[2], drivers[3]), g_logged = drivers;
    return drivers;
}
}  // namespace ds2coop::truckowner
