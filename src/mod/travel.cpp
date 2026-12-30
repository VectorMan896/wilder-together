#include "mod/travel.hpp"

#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

#include "imgui.h"
#include "mod/bodies_logic.hpp"
#include "mod/cargo.hpp"
#include "mod/feed.hpp"
#include "mod/hooks.hpp"
#include "mod/ingame.hpp"
#include "mod/log.hpp"
#include "mod/puppet.hpp"
#include "mod/selfcheck.hpp"
#include "mod/session.hpp"
#include "mod/solo_area.hpp"
#include "mod/travel_rules.hpp"

namespace ds2coop::travel {
namespace {

template <class T>
T Rd(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}

// DSFastTravelState (the game's state machine, one object). Its message, packed from +0xA: +8 / +0xC the buildings' numbers, +0x10 the ship's
// anchor point, +0x18 a place, +0x58 with the cargo, +0x59 a hot spring, +0x5A the ship goes with you in it.
constexpr std::size_t kState = 0x60, kNext = 0x68, kData = 0x80;
constexpr int kNone = 0xFFFF;
const char* const kStates[] = {"the fade before it", "the ship starts", "the ship moves", "you wake in the private room", "the world loads", "the end"};
using Start = void(__fastcall*)(char*, const char*);
Start g_start = nullptr;

struct Seen {  // written by the hook, on whichever thread
    char* machine = nullptr;
    int from = 0, to = 0;
    bool ship = false, place = false, spring = false, cargo = false, sails = false;
    std::uint16_t area = 0;
    double pos[3] = {};
    unsigned number = 0;
};
std::mutex g_lock;
Seen g_seen;

bool Running(const char* machine) {
    return machine && (Rd<int>(machine, kState) != kNone || Rd<int>(machine, kNext) != kNone);
}

void __fastcall StartDetour(char* machine, const char* message) {
    const bool before = Running(machine);
    g_start(machine, message);
    if (before || !Running(machine)) return;  // refused, or one is on already
    const char* data = Rd<const char*>(machine, kData);
    Seen s;
    s.machine = machine;
    s.from = Rd<int>(message, 0x12), s.to = Rd<int>(message, 0x16);
    s.ship = Rd<void*>(data, 0xA0) != nullptr;
    s.place = Rd<std::uint8_t>(data, 0x9B) != 0, s.spring = Rd<std::uint8_t>(data, 0x9A) != 0;
    s.cargo = Rd<std::uint8_t>(data, 0xB0) != 0, s.sails = Rd<std::uint8_t>(data, 0xB1) != 0;
    s.area = Rd<std::uint16_t>(data, 0x98);
    for (int i = 0; i < 3; ++i) s.pos[i] = Rd<double>(data, 0x58 + 8 * i);
    std::lock_guard lock(g_lock);
    s.number = g_seen.number + 1;
    g_seen = s;
}

// Where the ship lies in this world.
struct Ship {
    Key key{};
    std::uint16_t area = net::kAreaUnknown;
    double pos[3] = {};
};
void* CallAnchor() {
    static bool s_off = false;
    if (s_off || !game::Get().ship_anchor) return nullptr;
    __try {
        return reinterpret_cast<void*(__fastcall*)()>(game::Get().ship_anchor)();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        s_off = true;
        LOG("[travel] the ship's place cannot be read: not asked again in this run");
        return nullptr;
    }
}
Ship ReadShip() {
    Ship s;
    const void* anchor = CallAnchor();
    if (!anchor) return s;
    s.key = Rd<Key>(Rd<const void*>(anchor, 0x40), 0x10);
    s.area = Rd<std::uint16_t>(anchor, 0x48);
    for (int i = 0; i < 3; ++i) s.pos[i] = Rd<double>(anchor, 0x50 + 8 * i);
    return s;
}

double Metres(const double (&a)[3], const double (&b)[3]) { return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]); }

std::string Name(int player) { return session::DisplayName(player); }

// You walk about: no load, scene, menu, private room, hot spring, boss or training, and you are not down.
bool Free(void* entity, const game::GameState& w) {
    constexpr std::uint64_t kBusy = 1ull << 0 | 1ull << 1 | 1ull << 12 | 1ull << 14 | 1ull << 15 | 1ull << 16 | 1ull << 27 | 1ull << 41 | 1ull << 42;
    return entity && w.known && !w.loading && !w.cutscene && !game::PrivateRoom(w) && !(w.lo & kBusy) &&
           solo::FromState(w.lo, w.hi) == solo::Mode::shared && !solo::OwnPlace(game::CurrentArea());
}

struct Carried {
    int pieces = 0, others = 0;  // others: the host's, that you carry
};
Carried Count(void* entity) {
    net::Cargo c;
    Carried n;
    if (!entity || !game::ReadCarried(entity, &c)) return {-1, -1};
    for (const net::CargoPiece& p : c.pieces) ++n.pieces, n.others += (p.flags & net::kCargoHostPiece) != 0;
    return n;
}

void Tell(Step step, int traveller, const Ship* ship = nullptr) {
    if (!session::PartnerConnected()) return;
    net::WorldEvent e;
    e.kind = net::EventKind::travel, e.flag = step;
    if (ship) {
        e.guid = ship->key;
        for (int i = 0; i < 3; ++i) e.pos[i] = ship->pos[i];
    } else {
        e.guid[0] = static_cast<std::uint8_t>(traveller);
    }
    session::QueueEvent(e);
}

// ---- the question ----
Invite g_invite;
Ship g_their_ship;  // of the one you follow, when they arrived
std::string g_question;
double g_start_pos[3] = {};
Carried g_start_cargo;
std::mutex g_draw_lock;
std::string g_text, g_keys;
std::atomic<bool> g_visible{false};

void Show(const std::string& text, const std::string& keys) {
    std::lock_guard lock(g_draw_lock);
    g_text = text, g_keys = keys;
    g_visible = !text.empty();
}

// Once per press, only in the game and with no menu of ours open.
bool Pressed(int vk, bool& was) {
    const bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
    DWORD front = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &front);
    const bool now = down && !was && front == GetCurrentProcessId() && !ingame::Visible();
    was = down;
    return now;
}

// ---- what is looked at after a trip ----
struct Watch {  // of one other player
    Ms left = 0, back = 0, joined = 0;
    bool near_me = false;
};
Watch g_watch[session::kMaxPlayers];

int SlotOf(int player) {
    const int me = session::MyPlayer();
    return me >= 0 ? bodies::SlotOfPlayer(player + 1, me + 1) : 0;
}

// Their distance from you, or -1: not known, or on another map.
double Distance(int player, const game::WorldTransform& me, Ms now) {
    const session::PartyPeer p = session::ReadParty(player);
    if (!p.pose_ms || now > p.pose_ms + 1500 || !(p.pose.flags & net::Pose::kHasEntity)) return -1;
    return Metres(p.pose.pos, me.pos);
}

void Checks(const game::WorldTransform& me, bool free, Ms now) {
    for (int p = 0; p < session::kMaxPlayers; ++p) {
        Watch& w = g_watch[p];
        if (!session::PlayerConnected(p)) { w = {}; continue; }
        if (!free) {  // your own load or scene: nothing to see here, looked at after it
            for (Ms* t : {&w.left, &w.back, &w.joined}) if (*t) *t = now;
            continue;
        }
        const bool body = puppet::HasBody(SlotOf(p));
        const session::PartyPeer peer = session::ReadParty(p);
        const bool away = peer.pose_ms && !(peer.pose.flags & net::Pose::kHasEntity);
        if (w.left && now - w.left > 5000) {
            if (away) {  // a short trip can be over by now
                selfcheck::Auto("travel-leave", !body, "%s is on a trip, their body here is %s 5 s later", Name(p).c_str(), body ? "STILL THERE" : "gone");
                if (w.near_me && !body)
                    selfcheck::Ask("travel-leave", "%s has just travelled away. Did all of them go, with no cargo or gear left in the air?", Name(p).c_str());
            }
            w.left = 0;
        }
        if (w.back && now - w.back > 10000 && peer.pose_ms && now < peer.pose_ms + 1500) {
            if (peer.pose.flags & net::Pose::kHasEntity)
                selfcheck::Auto("travel-back", body, "%s has arrived %.0f m from you, their body here is %s", Name(p).c_str(), Metres(peer.pose.pos, me.pos), body ? "back" : "NOT back");
            w.back = 0;
        }
        if (w.joined && now - w.joined > 5000) {
            const double d = Distance(p, me, now);
            selfcheck::Auto("travel-together", d >= 0 && d < kTogether, "%s followed you: %.0f m from you 5 s after their arrival (-1: not on your map)", Name(p).c_str(), d);
            w.joined = 0;
        }
    }
}

void Follow(void* entity, const game::GameState& world, const game::WorldTransform& me, bool free, Ms now) {
    static bool s_yes = false, s_no = false;
    const bool yes = Pressed(VK_INSERT, s_yes), no = Pressed(VK_BACK, s_no);
    const int who = g_invite.Player();
    using State = Invite::State;
    if (g_invite.Is() == State::none) return Show({}, {});
    if (!session::PlayerConnected(who)) g_invite.Lost(who);
    if (yes && g_invite.Yes(now)) {
        LOG("[travel] you said yes: with %s", Name(who).c_str());
        Tell(comes, who);
    }
    if (no && g_invite.No()) LOG("[travel] you said no: you stay here");

    // The going itself is the co-op menu's "Go to partner".
    const session::PartyPeer peer = session::ReadParty(who);
    const bool there = peer.pose_ms && now < peer.pose_ms + 1500 && !(peer.pose.flags & net::Pose::kInCutscene) &&
                       (peer.pose.flags & (net::Pose::kHasEntity | net::Pose::kElsewhere)) && peer.pose.area != solo::kPrivate && !solo::OwnPlace(peer.pose.area);
    const bool riding = Rd<void*>(entity, 0x80) != nullptr;
    bool ground = true;
    if (g_invite.Is() == State::coming && g_invite.There() && there)
        ground = GroundIsShared(g_their_ship.key, ReadShip().key, Metres(peer.pose.pos, g_their_ship.pos));
    switch (g_invite.Tick(free && there && !riding && ground, now)) {
        case Invite::Now::go:
            for (int i = 0; i < 3; ++i) g_start_pos[i] = me.pos[i];
            g_start_cargo = Count(entity);
            LOG("[travel] going to %s: from %.0f %.0f %.0f to %.0f %.0f %.0f (map %u), with %d piece(s), %d of them the host's", Name(who).c_str(), me.pos[0],
                me.pos[1], me.pos[2], peer.pose.pos[0], peer.pose.pos[1], peer.pose.pos[2], peer.pose.area, g_start_cargo.pieces, g_start_cargo.others);
            puppet::RequestGoToPartner(who);
            break;
        case Invite::Now::given_up:
            LOG("[travel] %s did not come to a place you can go to within 20 minutes: you stay here", Name(who).c_str());
            feed::Post("You did not travel along: %s could not be reached", Name(who).c_str());
            break;
        case Invite::Now::nothing: break;
    }
    if (g_invite.Is() == State::going) {
        static Ms s_settled = 0;
        // Go to partner says no for a few seconds after a load: asked again while you have not moved.
        static Ms s_asked = 0;
        static int s_times = 0;
        if (s_asked < g_invite.Since()) s_asked = g_invite.Since(), s_times = 1;
        if (free && s_times < 3 && now - s_asked > 4000 && Metres(me.pos, g_start_pos) < 5 && !(Distance(who, me, now) >= 0 && Distance(who, me, now) < kTogether))
            s_asked = now, ++s_times, s_settled = 0, puppet::RequestGoToPartner(who);
        if (!free || now - g_invite.Since() < 2000) s_settled = 0;
        else if (!s_settled) s_settled = now;
        const bool late = now - g_invite.Since() > Invite::kLandMs;
        if (late || (s_settled && now - s_settled > 5000)) {
            const double d = Distance(who, me, now);
            const Carried c = Count(entity);
            selfcheck::Auto("travel-together", d >= 0 && d < kTogether, "you followed %s: %.0f m from them (-1: not on your map), %.0f m from where you were%s", Name(who).c_str(), d,
                            Metres(me.pos, g_start_pos), late ? ", and still not free after 2 minutes" : "");
            LOG("[travel] after going along: %d piece(s) carried, %d of them the host's (before: %d, %d)", c.pieces, c.others, g_start_cargo.pieces, g_start_cargo.others);
            Tell(joined, who);
            g_invite.Drop();
        }
    }
    const std::string name = Name(who);
    if (world.cutscene || world.loading) return Show({}, {});
    switch (g_invite.Is()) {
        case State::asked: return Show(g_question, "Insert: yes     Backspace: no");
        case State::coming:
            return Show(!g_invite.There() ? "You go to " + name + " when they have arrived"
                        : !ground         ? name + " is on the ship, which lies elsewhere in your world: you go when they are away from it"
                        : riding          ? "Get off to go to " + name
                                          : "You go to " + name + " as soon as both of you walk freely",
                        "Backspace: stay here");
        default: return Show({}, {});
    }
}

// ---- your own trip ----
void Yours(void* entity, const game::GameState& world, const game::WorldTransform& me, bool free, Ms now) {
    static Trip s_trip;
    static unsigned s_number = 0;
    static int s_state = kNone;
    static Ms s_began = 0;
    static Carried s_cargo;
    static double s_from[3] = {};
    Seen s;
    {
        std::lock_guard lock(g_lock);
        s = g_seen;
    }
    if (s.number != s_number) {
        s_number = s.number, s_state = kNone, s_began = now;
        s_cargo = Count(entity);
        for (int i = 0; i < 3; ++i) s_from[i] = me.pos[i];
        const Ship ship = ReadShip();
        LOG("[travel] trip %u starts: %s%s%s, building %08X to %08X, to %.0f %.0f %.0f on map %u, from %.0f %.0f %.0f on map %u; the choice about cargo %d; you carry %d piece(s), %d of them the host's",
            s.number, s.ship ? "the ship" : s.place ? "a place" : s.spring ? "a hot spring" : "a building", s.sails ? ", it moves with you in it" : "",
            s.ship ? " (its anchor point)" : "", static_cast<unsigned>(s.from), static_cast<unsigned>(s.to), s.pos[0], s.pos[1], s.pos[2], s.area, me.pos[0], me.pos[1], me.pos[2],
            game::CurrentArea(), s.cargo, s_cargo.pieces, s_cargo.others);
        LOG("[travel]   the ship lies at %.0f %.0f %.0f on map %u, %.0f m from you; you ride %s; state bits %llX %llX", ship.pos[0], ship.pos[1], ship.pos[2], ship.area,
            Metres(ship.pos, me.pos), Rd<void*>(entity, 0x80) ? game::ClassName(Rd<void*>(entity, 0x80)) : "nothing", static_cast<unsigned long long>(world.lo),
            static_cast<unsigned long long>(world.hi));
        s_trip.Begin(now);
        g_invite.Drop();
        Tell(leaves, session::MyPlayer());
    }
    if (!s_trip.On()) return;
    const bool running = Running(s.machine);
    if (const int state = running ? Rd<int>(s.machine, kState) : kNone; state != s_state) {
        s_state = state;
        LOG("[travel] +%.1f s: %s; you are at %.0f %.0f %.0f on map %u, state bits %llX", (now - s_began) / 1000.0,
            state == kNone ? "the game's trip is over" : state >= 0 && state < 6 ? kStates[state] : "an unknown step", me.pos[0], me.pos[1], me.pos[2], game::CurrentArea(),
            static_cast<unsigned long long>(world.lo));
    }
    switch (s_trip.Tick(running, free, now)) {
        case Trip::Now::arrived: {
            const Ship ship = ReadShip();
            const Carried c = Count(entity);
            LOG("[travel] +%.1f s: you walk at the other end, %.0f m from where you were, %.0f m from the target; you carry %d piece(s), %d of them the host's (before: %d, %d); the ship %.0f m from you on map %u",
                (now - s_began) / 1000.0, Metres(me.pos, s_from), Metres(me.pos, s.pos), c.pieces, c.others, s_cargo.pieces, s_cargo.others, Metres(ship.pos, me.pos), ship.area);
            // A ship on the other map is not under your feet.
            Ship told = ship;
            if (ship.area != game::CurrentArea()) told.key = {};
            Tell(arrived, session::MyPlayer(), &told);
            break;
        }
        case Trip::Now::given_up:
            LOG("[travel] the trip did not end within 20 minutes: the others are told not to wait");
            Tell(gone, session::MyPlayer());
            break;
        case Trip::Now::nothing: break;
    }
}

}  // namespace

void Install() {
    const bool ok = game::Get().fast_travel_start && hooks::Create("fast_travel_start", reinterpret_cast<Start>(game::Get().fast_travel_start), &StartDetour, &g_start);
    LOG("[travel] fast travel: %s", ok ? "the others are asked to travel together" : "its start was not found, nobody is asked");
}

void Apply(int player, const net::WorldEvent& e, unsigned long long now) {
    if (player < 0 || player >= session::kMaxPlayers || player == session::MyPlayer()) return;
    Watch& w = g_watch[player];
    const std::string name = Name(player);
    switch (e.flag) {
        case leaves: {
            game::WorldTransform me{};
            const session::PartyPeer p = session::ReadParty(player);
            w = {}, w.left = now;
            w.near_me = p.pose_ms && game::GetWorldTransform(game::LocalPlayerEntity(), &me) && Metres(p.pose.pos, me.pos) < 60;
            const bool asked = g_invite.Offer(player, now);
            if (asked) g_question = name + " travels. Travel together?";
            LOG("[travel] %s travels: %s", name.c_str(), asked ? "you are asked" : "not asked, you follow somebody already");
            break;
        }
        case arrived:
            w.left = 0, w.back = now;
            if (g_invite.Player() == player) {
                g_their_ship.key = e.guid;
                for (int i = 0; i < 3; ++i) g_their_ship.pos[i] = e.pos[i];
            }
            g_invite.Arrived(player);
            LOG("[travel] %s has arrived; the ship there is %s", name.c_str(), e.guid == Key{} ? "not known or on another map" : e.guid == ReadShip().key ? "at the same place in your world" : "NOT at that place in your world");
            break;
        case comes:
            LOG("[travel] %s says yes to player %d", name.c_str(), e.guid[0] + 1);
            if (e.guid[0] == session::MyPlayer()) feed::Post("%s travels along with you", name.c_str());
            break;
        case joined:
            if (e.guid[0] == session::MyPlayer()) w.joined = now;
            break;
        case gone:
            w.left = 0;
            g_invite.Lost(player);
            break;
        default: break;
    }
}

void Tick(void* entity, const game::GameState& world, unsigned long long now) {
    game::WorldTransform me{};
    const bool have = entity && game::GetWorldTransform(entity, &me);
    const bool free = have && Free(entity, world);
    Yours(entity, world, me, free, now);
    if (!session::PartnerConnected()) {
        g_invite.Drop();
        return Show({}, {});
    }
    Follow(entity, world, me, free, now);
    Checks(me, free, now);
}

bool Ask(int player, const std::string& question, unsigned long long now) {
    if (!g_invite.Offer(player, now)) return false;
    g_their_ship = {}, g_question = question;
    g_invite.Arrived(player);
    return true;
}

bool Visible() { return g_visible.load(std::memory_order_relaxed); }

void Draw() {
    if (!Visible()) return;
    std::string text, keys;
    {
        std::lock_guard lock(g_draw_lock);
        text = g_text, keys = g_keys;
    }
    const float f = ImGui::GetFontSize();
    ImGui::SetNextWindowPos({ImGui::GetIO().DisplaySize.x * 0.5f, f * 8}, ImGuiCond_Always, {0.5f, 0});  // below a question of selfcheck.cpp
    ImGui::SetNextWindowBgAlpha(0.85f);
    if (ImGui::Begin("##travel", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                                              ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::PushTextWrapPos(f * 30);
        ImGui::TextUnformatted(text.c_str());
        ImGui::PopTextWrapPos();
        ImGui::TextDisabled("%s", keys.c_str());
    }
    ImGui::End();
}

}  // namespace ds2coop::travel
