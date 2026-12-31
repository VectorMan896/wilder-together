#include "mod/partnerhits.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <vector>

#include "mod/bodies_logic.hpp"
#include "mod/edition.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/selfcheck.hpp"
#include "mod/session.hpp"

namespace ds2coop::partnerhits {
namespace {

using Time = unsigned long long;

// The description of an impact effect (0xE0 bytes): two MaterialTypeResource, a context, where and how.
constexpr std::size_t kSize = 0xE0, kBy = 0x0, kOn = 0x8, kContext = 0x18, kAxes = 0x20, kAt = 0x50, kWay = 0x60, kStrength = 0x90,
                      kJoint = 0xA0, kColour = 0xA4;
constexpr std::size_t kFlags[7] = {0xA8, 0xA9, 0xAA, 0xD0, 0xD1, 0xD2, 0xD3};
constexpr std::size_t kMsgWhat = 0x10, kMsgNone = 0x18;          // MsgAdjustImpactProperties: the description; "draw none"
constexpr std::size_t kMadeLetGo = 0x2, kMadeOnce = 0x241, kMadeAt = 0x1F0;  // the effect made: its place in the world is a WorldTransform
// The effect system: the pairs of materials that have effects now, a hash table of 0x28 byte entries (the two materials, +0x20 used).
constexpr std::size_t kPairs = 0x18, kPairsSize = 0x24, kPair = 0x28, kPairUsed = 0x20, kPairsLock = 0x2448;
constexpr std::size_t kGuid = 0x10, kParent = 0x28;  // MaterialTypeResource

using AdjustFn = void(__fastcall*)(void* life, char* msg);
using MakeFn = char*(__fastcall*)(char* system, const char* what);
AdjustFn g_adjust = nullptr;
MakeFn g_make = nullptr;
using BlowFn = bool(__fastcall*)(void* attack, void* struck, const char* damage, void* part);
BlowFn g_blow = nullptr;
constexpr std::size_t kDamageAt = 0x98;  // where it struck, three f64

struct Asked {  // your life component let an effect through; it is made a moment later, or not
    const void* by = nullptr;
    float at[3] = {};
    Time ms = 0;
};
struct Drawn {
    const char *by = nullptr, *on = nullptr;
    net::Hit hit;
    double at[3] = {};
};
std::atomic<const void*> g_life{nullptr};  // yours
std::atomic<char*> g_system{nullptr};
std::atomic<int> g_waiting{0};
std::mutex g_lock;
std::vector<Asked> g_asked;
std::vector<Drawn> g_drawn;
// Your blow struck something: the effect the game makes there within kBlowMs is the blow's. Who makes it differs with what was struck, so it
// is known by its place: not your own steps, which are at your feet.
constexpr Time kBlowMs = 300;
constexpr double kBlowNear = 0.7;
struct Blow {
    double at[3] = {};
    Time ms = 0;
    bool drew = false;
};
std::vector<Blow> g_blows;
std::atomic<int> g_blows_n{0};

void __fastcall AdjustDetour(void* life, char* msg) {
    g_adjust(life, msg);
    const char* what = *reinterpret_cast<const char* const*>(msg + kMsgWhat);
    if (life != g_life.load(std::memory_order_relaxed) || msg[kMsgNone] || !what) return;
    Asked a;
    a.by = *reinterpret_cast<const void* const*>(what + kBy);
    std::memcpy(a.at, what + kAt, sizeof(a.at));
    a.ms = GetTickCount64();
    std::lock_guard<std::mutex> l(g_lock);
    if (g_asked.size() < 32) g_asked.push_back(a);
    g_waiting = static_cast<int>(g_asked.size());
}

bool OnYou(const char* what) {
    if (!g_waiting.load(std::memory_order_relaxed)) return false;
    std::lock_guard<std::mutex> l(g_lock);
    const auto it = std::find_if(g_asked.begin(), g_asked.end(), [&](const Asked& a) {
        return a.by == *reinterpret_cast<const void* const*>(what + kBy) && !std::memcmp(a.at, what + kAt, sizeof(a.at));
    });
    if (it == g_asked.end()) return false;
    g_asked.erase(it);
    g_waiting = static_cast<int>(g_asked.size());
    return true;
}

bool __fastcall BlowDetour(void* attack, void* struck, const char* damage, void* part) {
    const bool lands = g_blow(attack, struck, damage, part);
    Blow b;
    if (!lands || !struck || !game::ReadMemory(damage + kDamageAt, b.at, sizeof(b.at))) return lands;
    for (int slot = 1; slot < bodies::kSlots; ++slot)
        if (struck == game::BodyInSlot(slot)) return lands;  // a partner's body: they are not hit
    b.ms = GetTickCount64();
    std::lock_guard<std::mutex> l(g_lock);
    if (g_blows.size() < 16) g_blows.push_back(b);
    g_blows_n = static_cast<int>(g_blows.size());
    return lands;
}

bool OfYourBlow(const double at[3]) {
    if (!g_blows_n.load(std::memory_order_relaxed)) return false;
    const Time now = GetTickCount64();
    std::lock_guard<std::mutex> l(g_lock);
    for (Blow& b : g_blows)
        if (!b.drew && now <= b.ms + kBlowMs && std::hypot(at[0] - b.at[0], at[1] - b.at[1], at[2] - b.at[2]) <= kBlowNear) return b.drew = true;
    return false;
}

char* __fastcall MakeDetour(char* system, const char* what) {
    g_system.store(system, std::memory_order_relaxed);
    const bool on_you = OnYou(what);
    char* made = g_make(system, what);
    if (!made) return made;
    game::WorldTransform at;
    std::memcpy(&at, made + kMadeAt, sizeof(at));
    const bool blow = !on_you && OfYourBlow(at.pos);
    if (!on_you && !blow) return made;
    Drawn d;
    d.by = *reinterpret_cast<const char* const*>(what + kBy), d.on = *reinterpret_cast<const char* const*>(what + kOn);
    std::memcpy(&d.hit.context, what + kContext, 4);
    std::memcpy(&d.hit.strength, what + kStrength, 4);
    for (int i = 0; i < 7; ++i) d.hit.flags |= what[kFlags[i]] ? 1 << i : 0;
    if (blow) d.hit.flags |= net::Hit::kBlow;
    std::memcpy(d.at, at.pos, sizeof(d.at)), std::memcpy(d.hit.rot, at.rot, sizeof(d.hit.rot));
    float axes[9], way[3];
    for (int r = 0; r < 3; ++r) std::memcpy(axes + 3 * r, what + kAxes + 0x10 * r, 12);
    std::memcpy(way, what + kWay, 12);
    net::Turn(axes, at.rot, way, d.hit.way);
    std::lock_guard<std::mutex> l(g_lock);
    if (g_drawn.size() < 32) g_drawn.push_back(d);
    return made;
}

// Both read the game's table under its own lock. Null or false after a fault too.
const char* FindMaterial(char* system, const std::uint8_t* guid, const char* itself) {
    auto* lock = reinterpret_cast<SRWLOCK*>(system + kPairsLock);
    const char* found = nullptr;
    AcquireSRWLockShared(lock);
    __try {
        const char* e = *reinterpret_cast<const char* const*>(system + kPairs);
        const int n = *reinterpret_cast<const int*>(system + kPairsSize);
        for (int i = 0; e && !found && i < n; ++i, e += kPair) {
            if (!*reinterpret_cast<const std::uint32_t*>(e + kPairUsed)) continue;
            for (int k = 0; k < 2 && !found; ++k) {
                const char* m = *reinterpret_cast<const char* const*>(e + 8 * k);
                if (m && (itself ? m == itself : !std::memcmp(m + kGuid, guid, 16))) found = m;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        found = nullptr;
    }
    ReleaseSRWLockShared(lock);
    return found;
}

// A material's GUID. One without effects of its own takes those of its parent, as the game does (0x3D2660): the others' games know that one.
bool GuidOf(char* system, const char* material, std::array<std::uint8_t, 16>* out) {
    const char* m = material;
    for (int depth = 0; m && depth < 16; ++depth) {
        if (FindMaterial(system, nullptr, m)) return game::ReadMemory(m + kGuid, out->data(), 16);
        const char* parent = nullptr;
        if (!game::ReadMemory(m + kParent, &parent, sizeof(parent))) return false;
        m = parent;
    }
    return material && game::ReadMemory(material + kGuid, out->data(), 16);
}

char* CallMake(char* system, const char* what) {
    __try {
        char* made = g_make(system, what);
        if (made) made[kMadeLetGo] = made[kMadeLetGo + 1] = made[kMadeOnce] = 1;  // as every caller that keeps no hold of it
        return made;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return reinterpret_cast<char*>(1);
    }
}

bool g_off = false;
int g_lines = 0;

void Show(const char* who, bool alone, void* body, const net::Hit& h, void* local_entity) {
    game::WorldTransform at{}, you{};
    const auto state = game::ReadGameState();
    char* system = g_system.load();
    if (g_off || state.loading || state.cutscene || !system || !body || !game::GetWorldTransform(body, &at)) return;
    const bool near_you = local_entity && game::GetWorldTransform(local_entity, &you) &&
                          std::hypot(at.pos[0] - you.pos[0], at.pos[1] - you.pos[1], at.pos[2] - you.pos[2]) <= 20;
    const char* by = FindMaterial(system, h.by.data(), nullptr);
    const char* on = FindMaterial(system, h.on.data(), nullptr);
    char* made = nullptr;
    if (by && on) {
        alignas(32) char what[kSize] = {};
        std::memcpy(what + kBy, &by, 8), std::memcpy(what + kOn, &on, 8);
        std::memcpy(what + kContext, &h.context, 4);
        for (int r = 0; r < 3; ++r) std::memcpy(what + kAxes + 0x10 * r, h.rot + 3 * r, 12);
        const float place[4] = {float(at.pos[0] + h.at[0]), float(at.pos[1] + h.at[1]), float(at.pos[2] + h.at[2]), 1};
        std::memcpy(what + kAt, place, sizeof(place));
        std::memcpy(what + kWay, h.way, 12);
        std::memcpy(what + kStrength, &h.strength, 4);
        const std::uint32_t joint = 0xFFFFFFFF, colour = 0xFF00FFFF;  // none, as the game's own empty description
        std::memcpy(what + kJoint, &joint, 4), std::memcpy(what + kColour, &colour, 4);
        for (int i = 0; i < 7; ++i) what[kFlags[i]] = h.flags >> i & 1;
        made = CallMake(system, what);
        if (made == reinterpret_cast<char*>(1)) {
            g_off = true, made = nullptr;
            LOG("[hit] FAULT drawing a hit: off for this game run");
        }
    }
    const bool blow = h.flags & net::Hit::kBlow;
    const char* result = made ? "drawn" : g_off ? "a fault" : !by ? "what hit them has no effects here" : !on ? "their material has no effects here" : "the game made none";
    if (g_lines++ < 200)
        LOG("[hit] %s %s: %02X%02X%02X%02X on %02X%02X%02X%02X, context %08X, %.2f %.2f %.2f from their place: %s", blow ? "a blow of" : "on", who, h.by[0], h.by[1], h.by[2], h.by[3],
            h.on[0], h.on[1], h.on[2], h.on[3], h.context, h.at[0], h.at[1], h.at[2], result);
    if (!near_you) return;  // far off the game makes none
    if (blow) {
        selfcheck::Auto("blow-shown", made != nullptr, "a blow of %s: %s", who, result);
        if (made) selfcheck::Ask("blow-shown", alone ? "You struck something: did you hear and see the hit at the F8 body too?" : "%s just struck something: did you hear and see the hit land?", who);
        return;
    }
    selfcheck::Auto("hit-shown", made != nullptr, "a hit on %s: %s", who, result);
    if (made) selfcheck::Ask("hit-shown", alone ? "You were hit: did the F8 body show the same blood or sparks, at the same place?"
                                                : "%s was just hit: did you see blood or sparks on them?", who);
}

}  // namespace

void Install() {
    if constexpr (!kDevTools) return;
    const auto& a = game::Get();
    const bool ok = a.life_impact && a.impact_make && hooks::Create("life_impact", reinterpret_cast<AdjustFn>(a.life_impact), &AdjustDetour, &g_adjust) &&
                    hooks::Create("impact_make", reinterpret_cast<MakeFn>(a.impact_make), &MakeDetour, &g_make);
    const bool blows = ok && a.player_blow && hooks::Create("player_blow", reinterpret_cast<BlowFn>(a.player_blow), &BlowDetour, &g_blow);
    LOG("[hit] hits on players are shown to the others: %d; what their blows strike: %d", ok, blows);
}

void Tick(void* local_entity, Time now) {
    if constexpr (!kDevTools) return;
    if (!g_make) return;
    g_life = local_entity ? game::FindComponent(local_entity, "DSPlayerLifeComponent") : nullptr;
    std::vector<Drawn> drawn;
    {
        std::lock_guard<std::mutex> l(g_lock);
        drawn.swap(g_drawn);
        std::erase_if(g_asked, [&](const Asked& a) { return now > a.ms + 2000; });
        g_waiting = static_cast<int>(g_asked.size());
        std::erase_if(g_blows, [&](const Blow& b) {
            if (now <= b.ms + kBlowMs) return false;
            if (g_lines++ < 200) LOG("[hit] your blow landed: the game drew %s", b.drew ? "its effect" : "nothing there");
            return true;
        });
        g_blows_n = static_cast<int>(g_blows.size());
    }
    const bool alone = !session::PartnerConnected();
    game::WorldTransform you{};
    char* system = g_system.load();
    if (!drawn.empty() && system && local_entity && game::GetWorldTransform(local_entity, &you))
        for (Drawn& d : drawn) {
            for (int i = 0; i < 3; ++i) d.hit.at[i] = float(d.at[i] - you.pos[i]);
            const bool named = GuidOf(system, d.by, &d.hit.by) && GuidOf(system, d.on, &d.hit.on), sound = named && net::Sound(d.hit);
            if (g_lines++ < 200)
                LOG("[hit] yours: %02X%02X%02X%02X on %02X%02X%02X%02X, context %08X, flags %02X, strength %.2f, %.2f %.2f %.2f from your place%s", d.hit.by[0], d.hit.by[1],
                    d.hit.by[2], d.hit.by[3], d.hit.on[0], d.hit.on[1], d.hit.on[2], d.hit.on[3], d.hit.context, d.hit.flags, d.hit.strength, d.hit.at[0], d.hit.at[1],
                    d.hit.at[2], sound ? "" : ": not told, out of bounds");
            if (!sound) selfcheck::Auto(d.hit.flags & net::Hit::kBlow ? "blow-shown" : "hit-shown", false, "your own hit could not be told: %s", named ? "out of bounds" : "a material without a GUID");
            else if (alone) Show("you", true, game::BodyInSlot(1), d.hit, local_entity);
            else session::QueueHit(d.hit);
        }
    std::vector<session::PartnerHit> in;
    session::TakePartnerHits(&in);
    const int me = session::MyPlayer();
    for (const session::PartnerHit& p : in) {
        const int slot = me >= 0 ? bodies::SlotOfPlayer(p.player + 1, me + 1) : 0;
        if (slot > 0) Show(session::DisplayName(p.player).c_str(), false, game::BodyInSlot(slot), p.hit, local_entity);
    }
}

}  // namespace ds2coop::partnerhits
