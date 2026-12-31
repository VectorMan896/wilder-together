#include "mod/swarmtargets.hpp"

#include <windows.h>
#include <intrin.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <mutex>

#include "mod/bodies_logic.hpp"
#include "mod/bossaim.hpp"
#include "mod/creature_rules.hpp"
#include "mod/edition.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/puppet.hpp"
#include "mod/selfcheck.hpp"
#include "mod/session.hpp"

namespace ds2coop::swarmtargets {
namespace {
using Time = unsigned long long;
using creatures::Apart;

// DSChiralCreatureAiComponent: its entity, its swarm, its state, the middle of its target.
constexpr std::size_t kEntity = 0x48, kSwarm = 0x50, kState = 0x60, kAim = 0x90;
constexpr std::uint8_t kChases = 2, kCloseIn = 3;
// DSChiralCreatureComponent: its radius, where its middle is; the time to its next attack, above 0 only after one that hit something (0x1B6B276).
constexpr std::size_t kRadius = 0xF0, kPlace = 0xF8, kAttacked = 0x3B0;
// What a player's hit sets in it (its MsgDamage, 0x1B6CCD5): two bits, with which it chases whoever its target is, and for how many seconds
// they stay; not while it rests after a chase.
constexpr std::size_t kFlags = 0xC8, kRousedFor = 0x630, kRests = 0x634, kEntityId = 0x320;
constexpr std::uint64_t kRoused = 0x1100;
// What object_of_id returns: a place, and a box from +0x50 to +0x68. The AI's update reads nothing else of it.
constexpr std::size_t kRecordPlace = 0x10, kRecordBox = 0x50, kRecordSize = 0x80;
constexpr std::uintptr_t kUpdateSize = 0x760;

using UpdateFn = void(__fastcall*)(char* ai, float dt);
using ObjectFn = char*(__fastcall*)(void* service, const std::uint64_t* id);
UpdateFn g_update = nullptr;
ObjectFn g_object = nullptr;

struct Led {
    char* ai = nullptr;
    int slot = 0;  // the body it was given in its last update, 0: you
    Time ms = 0;
};
std::mutex g_lock;
creatures::Target g_targets[bodies::kMaxBodies];  // under g_lock, as all below
int g_count = 0;
double g_you[3] = {};
Time g_ms = 0;               // of the last tick: targets that are not renewed are none
std::map<void*, Led> g_led;  // by the swarm's entity: those given a body, until they have been looked at

struct Other {
    creatures::Alarm rule;
    int player = 0;             // whose game told it last
    Time told = 0, since = 0;   // the last time, and the first of this chase
    Time seen = 0;              // its last update here
    bool chases = false, tell = false, rests = false, reached = false, judged = false;
    Time could = 0;             // since when the player it chases there is a target here
    double pos[3] = {};
};
std::map<std::uint64_t, Other> g_others;  // by content id: the swarms that chase here or in another game

// Roused by another game's: whether its own update is to find it so. Under g_lock.
bool Rouse(const char* ai, const char* swarm, const void* entity, Time now) {
    const std::uint64_t id = *reinterpret_cast<const std::uint64_t*>(static_cast<const char*>(entity) + kEntityId);
    const std::uint8_t state = static_cast<std::uint8_t>(ai[kState]);
    const bool chases = state == kChases || state == kCloseIn;
    auto it = g_others.find(id);
    if (it == g_others.end()) {
        if (!chases || !id || g_others.size() >= 64) return false;
        it = g_others.try_emplace(id).first;
    }
    Other& o = it->second;
    const bool told = o.told && now - o.told < creatures::kChasingFreshMs;
    // Only while the player it chases there is a target here too: it must not be sent at you instead.
    const int slot = told ? bodies::SlotOfPlayer(o.player + 1, session::MyPlayer() + 1) : 0;
    const bool there = std::any_of(g_targets, g_targets + g_count, [&](const auto& t) { return t.slot == slot; });
    o.tell = o.rule.Step(chases, told);
    o.seen = now, o.chases = chases, o.rests = *reinterpret_cast<const float*>(swarm + kRests) > 0;
    o.reached |= told && chases;
    if (!there) o.could = 0;
    else if (!o.could) o.could = now;
    std::memcpy(o.pos, swarm + kPlace, sizeof(o.pos));
    return told && there && o.rule.theirs() && !o.rests;
}

// The update that runs on this thread and the answer it gets.
struct Asking {
    const double* body = nullptr;
    bool made = false;
    alignas(16) char record[kRecordSize];
};
thread_local Asking* t_asking = nullptr;

void __fastcall UpdateDetour(char* ai, float dt) {
    creatures::Target target;
    {
        char* swarm = *reinterpret_cast<char**>(ai + kSwarm);
        void* entity = *reinterpret_cast<void**>(ai + kEntity);
        const Time now = GetTickCount64();
        std::lock_guard<std::mutex> l(g_lock);
        if (swarm && g_count && now - g_ms < 500) {
            const int slot = creatures::Nearest(reinterpret_cast<const double*>(swarm + kPlace), g_you, g_targets, g_count);
            for (int i = 0; slot && i < g_count; ++i)
                if (g_targets[i].slot == slot) target = g_targets[i];
        }
        if (swarm && entity && now - g_ms < 500 && Rouse(ai, swarm, entity, now)) {
            *reinterpret_cast<std::uint64_t*>(swarm + kFlags) |= kRoused;
            float& left = *reinterpret_cast<float*>(swarm + kRousedFor);
            left = std::max(left, 1.0f);
        }
        if (const auto it = g_led.find(entity); it != g_led.end()) it->second = {ai, target.slot, now};
        else if (target.slot && g_led.size() < 64) g_led[entity] = {ai, target.slot, now};
    }
    if (!target.slot) return g_update(ai, dt);
    Asking asking;
    asking.body = target.pos;
    t_asking = &asking;
    g_update(ai, dt);
    t_asking = nullptr;
}

// Everyone else in the game asks this too, also what the update calls: only the update's own calls get the body.
char* __fastcall ObjectDetour(void* service, const std::uint64_t* id) {
    char* own = g_object(service, id);
    Asking* a = t_asking;
    if (!a || !own || reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - reinterpret_cast<std::uintptr_t>(game::Get().swarm_ai_update) >= kUpdateSize)
        return bossaim::Answer(own, id, _ReturnAddress());
    if (a->made) return a->record;  // also when it asks for the vehicle you ride, after you
    a->made = true;
    // The player's own box, moved to the body.
    double at[3], box[6];
    std::memcpy(at, own + kRecordPlace, sizeof(at)), std::memcpy(box, own + kRecordBox, sizeof(box));
    for (int i = 0; i < 6; ++i) box[i] += a->body[i % 3] - at[i % 3];
    std::memset(a->record, 0, sizeof(a->record));
    std::memcpy(a->record + kRecordPlace, a->body, sizeof(at)), std::memcpy(a->record + kRecordBox, box, sizeof(box));
    return a->record;
}

// The swarms that chase: told to the others, once a second; and whether one that was told is up here too.
void Tell(Time now) {
    static Time s_told = 0;
    if (now - s_told < 1000) return;
    s_told = now;
    std::lock_guard<std::mutex> l(g_lock);
    std::erase_if(g_others, [&](auto& it) {
        Other& o = it.second;
        const bool told = o.told && now - o.told < creatures::kChasingFreshMs;
        if (now - o.seen > 3000 && !told) return true;
        if (o.tell && now - o.seen < 1000 && session::PartnerConnected()) {
            creatures::Swarm s;
            s.id = it.first, s.area = game::CurrentArea();
            std::copy_n(o.pos, 3, s.pos);
            net::WorldEvent e = creatures::ToEvent(s);
            e.flag = creatures::kChasing;
            session::QueueEvent(e, 2);
        }
        if (told && !o.judged && o.seen && (o.reached || (o.could && now - std::max(o.could, o.since) > 8000))) {
            o.judged = true;
            selfcheck::Auto("swarm-roused", o.reached, "a swarm chases in player %d's game, and the same one here (%.0f %.0f %.0f) %s%s", o.player + 1, o.pos[0], o.pos[1], o.pos[2],
                            o.reached ? "does too" : "is calm after 8 s", o.rests ? ", it rests after a chase" : "");
        }
        return !o.chases && !told;
    });
}
}  // namespace

void Chasing(int player, const net::WorldEvent& e) {
    creatures::Swarm s;
    std::memcpy(&s.id, e.guid.data(), 8), std::memcpy(&s.area, e.guid.data() + 14, 2);
    if (!s.id || !session::Active() || s.area != game::CurrentArea()) return;
    const Time now = GetTickCount64();
    std::lock_guard<std::mutex> l(g_lock);
    if (g_others.size() >= 64 && !g_others.contains(s.id)) return;
    Other& o = g_others[s.id];
    if (!o.told || now - o.told >= creatures::kChasingFreshMs) {
        o.since = now, o.reached = o.judged = false;
        static int s_logs = 0;
        if (s_logs++ < 200) LOG("[swarm] number %llX chases in player %d's game", static_cast<unsigned long long>(s.id), player + 1);
    }
    o.told = now, o.player = player;
}

bool CanBeTarget(int slot, Time now, double pos[3]) {
    static const void* s_partners[bodies::kSlots] = {};  // the body a player had here: it can stand a moment longer than they stay
    void* body = game::BodyInSlot(slot);
    game::WorldTransform t{};
    if (!body || puppet::InRoom(slot) || !game::EntityVisible(body) || !game::GetWorldTransform(body, &t)) return false;
    std::uint8_t character[16], pieces;
    bool scene = false;  // under a worn character the body is hidden all the time (castload.cpp): that one is seen
    if (game::EntityHiddenOverride(body) && (!puppet::WornCharacter(slot, character, &scene, &pieces) || scene)) return false;
    const int player = session::Active() ? bodies::PlayerOfSlot(slot, session::MyPlayer() + 1) - 1 : -1;
    if (puppet::FollowsYou(slot)) {  // the test keys
    } else if (player >= 0 && session::PlayerConnected(player)) {
        s_partners[slot] = body;
        const session::PartyPeer p = session::ReadParty(player);
        // Flags: an entity, and nothing else (as nametag.cpp).
        if (!p.pose_ms || now > p.pose_ms + 1250 || p.pose.flags != net::Pose::kHasEntity || p.status.cinematic ||
            net::OtherMap(p.pose.area, game::CurrentArea()))
            return false;
    } else if (s_partners[slot] == body) {
        return false;  // its player has left
    }
    std::copy_n(t.pos, 3, pos);
    return true;
}

namespace {
struct Watch {
    creatures::Chase chase;
    int slot = 0;  // given now
    double at[3] = {};
    Time ms = 0, alone = 0, ended = 0;
    bool told_chase = false, told_harmless = false, told_back = false, hit = false;
};
std::map<void*, Watch> g_watch;  // game thread

template <class T>
bool Rd(const void* p, std::size_t at, T* out) {
    return p && game::ReadMemory(static_cast<const char*>(p) + at, out, sizeof(T));
}
struct Place {
    double at[3];
};

// False when there is nothing more to see of it.
bool Look(void* entity, const Led& led, const creatures::Target* targets, int count, const double* you, Time now) {
    Watch& w = g_watch[entity];
    const char* swarm = nullptr;
    std::uint8_t state = 0;
    float attacked = 0, radius = 0;
    Place place, aim;
    if (now - led.ms > 3000 || !game::IsKindOf(entity, ".?AVEntity@@") || !Rd(led.ai, kSwarm, &swarm) || !Rd(led.ai, kState, &state) ||
        !Rd(led.ai, kAim, &aim) || !Rd(swarm, kRadius, &radius) || !Rd(swarm, kPlace, &place) || !Rd(swarm, kAttacked, &attacked))
        return false;
    const creatures::Target* body = std::find_if(targets, targets + count, [&](const auto& t) { return t.slot == led.slot; });
    if (body == targets + count) body = nullptr;
    if (led.slot != w.slot) {
        static int s_logs = 0;
        if (s_logs++ < 300)
            LOG("[swarm] %p at %.0f %.0f %.0f goes for %s %d now, state %u; you are %.0f m from it", entity, place.at[0], place.at[1], place.at[2],
                led.slot ? "body" : "you, the game's choice:", led.slot, state, Apart(place.at, you));
        w.slot = led.slot, w.chase = {}, w.ms = 0, w.alone = 0, w.hit = false;
        w.ended = led.slot ? 0 : now;
    }
    if (body) {
        const double off = Apart(place.at, body->pos), from_you = Apart(place.at, you);
        const double reach = std::clamp(radius, 0.f, 20.f) + 3;  // as near as it comes before it closes in (0x1B5D670)
        if (w.ms && !w.told_chase && (state == kChases || state == kCloseIn)) {
            w.chase.Step(w.at, place.at, body->pos, you, reach, (now - w.ms) / 1000.0);
            if (const auto ok = w.chase.Verdict()) {
                w.told_chase = true;
                selfcheck::Auto("swarm-chases", *ok, "a swarm given body %d ran %.1f m nearer to it and %.1f m nearer to you; it is %.1f m from the body and %.1f m from you",
                                led.slot, w.chase.body(), w.chase.you(), off, from_you);
                if (*ok && Apart(body->pos, you) < 40)
                    selfcheck::Ask("swarm-chases", "Small chiral creatures ran at the other player's body. Did they run at it and stay around it, as they do with you?");
            }
        }
        // At the body and far from you: did it bite anything?
        if (off <= reach && from_you > reach + 10) {
            if (!w.alone) w.alone = now;
            if (now - w.alone > 3000) w.hit |= attacked > 0;  // an attack on you before that has run out by then
            if (!w.told_harmless && (w.hit || now - w.alone > 8000)) {
                w.told_harmless = true;
                selfcheck::Auto("swarm-harmless", !w.hit, "a swarm was at body %d for %.0f s, %.0f m from you: its attack %s", led.slot, (now - w.alone) / 1000.0, from_you,
                                w.hit ? "HIT something" : "never hit anything");
            }
        } else {
            w.alone = 0;
        }
    } else if (!led.slot && w.ended && now - w.ended > 1000 && !w.told_back) {
        w.told_back = true;
        const double off = Apart(aim.at, you);
        selfcheck::Auto("swarm-returns", off < 10, "a second after a swarm was let go of a body its target is %.1f m from you", off);
    }
    std::copy_n(place.at, 3, w.at), w.ms = now;
    return led.slot || !w.told_back;
}

}  // namespace

void Install() {
    if constexpr (kDevTools) {
        const auto& a = game::Get();
        if (!a.swarm_ai_update || !a.object_of_id) {
            LOG("[swarm] swarms go for you only: the game's functions were not found");
            return;
        }
        if (hooks::Create("object_of_id", a.object_of_id, &ObjectDetour, &g_object)) hooks::Create("swarm_ai_update", a.swarm_ai_update, &UpdateDetour, &g_update);
    }
}

void Tick(void* local_entity, Time now) {
    if (!g_update) return;
    creatures::Target targets[bodies::kMaxBodies];
    int count = 0;
    const game::GameState s = game::ReadGameState();
    game::WorldTransform you{};
    if (local_entity && s.known && !s.loading && !s.cutscene && !game::PrivateRoom(s) && game::GetWorldTransform(local_entity, &you))
        for (int slot = 1; slot < bodies::kSlots; ++slot)
            if (CanBeTarget(slot, now, targets[count].pos)) targets[count++].slot = slot;
    std::map<void*, Led> led;
    {
        std::lock_guard<std::mutex> l(g_lock);
        std::copy_n(targets, bodies::kMaxBodies, g_targets), g_count = count, g_ms = now;
        std::copy_n(you.pos, 3, g_you);
        if (s.loading) g_led.clear(), g_others.clear();
        led = g_led;
    }
    if (s.loading) g_watch.clear();
    else Tell(now);
    static Time s_looked = 0;
    if (led.empty() || !local_entity || now - s_looked < 250) return;
    s_looked = now;
    for (const auto& [entity, l] : led)
        if (!Look(entity, l, targets, count, you.pos, now)) {
            g_watch.erase(entity);
            std::lock_guard<std::mutex> k(g_lock);
            g_led.erase(entity);
        }
}

}  // namespace ds2coop::swarmtargets
