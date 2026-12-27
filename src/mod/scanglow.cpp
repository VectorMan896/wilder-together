#include "mod/scanglow.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "mod/bodies_logic.hpp"
#include "mod/castload.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/puppet.hpp"

namespace ds2coop::scanglow {
namespace {
constexpr const char* kComponent = "DSOutlineEffectComponent";
constexpr std::size_t kMost = 160;    // things glowing at once
constexpr int kOdradekSensor = 11;    // EDSOutlineEffectType: what the game gives cargo your scan finds
// How bright a scanned porter is: blue, 0 0 4.95 and 0 0 1 (log 2026-12-25 14:03; a MULE's red is 4.95 0.08 0.03 for both).
constexpr float kGlowLevel = 4.95f, kOutlineLevel = 1.0f;

using AddFn = void*(__fastcall*)(void* entity, void* resource);
using RemoveFn = void(__fastcall*)(void* entity, void* component, bool);
AddFn g_add = nullptr;
bool g_broken = false;
std::atomic<unsigned long long> g_partner_scan_ms{0};  // a teammate's scan runs in your game: when it started, 0 once told
std::atomic<int> g_found{0};                           // glows the game itself put on since then

struct Glow {
    void* entity;
    void* component;
    std::uint64_t bt = 0;  // the BT it belongs to
};
std::vector<Glow> g_glows;        // game thread: those put on by the mod
std::vector<Glow> g_bt_glows;     // game thread: the red ones on BTs
std::vector<void*> g_people;      // game thread: may be dead by now, check before use

template <class T>
T Rd(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}

// The game's table of looks: DSBaggageOutlineConfig, its OutlineTypeSets (+0x20 type, +0x28 resource, +0x30 life time).
const void* Set(int type) {
    const void* config = Rd<const void*>(Rd<const void*>(game::Get().outline_config_global, 0), 0x18);
    const int n = Rd<std::int32_t>(config, 0x30);
    const void* sets = Rd<const void*>(config, 0x38);
    for (int i = 0; sets && i < n && i < 64; ++i) {
        const void* set = Rd<const void*>(sets, std::size_t(i) * 8);
        if (set && Rd<std::uint8_t>(set, 0x20) == type && game::IsClass(set, "DSBaggageOutlineTypeSet")) return set;
    }
    return nullptr;
}

void* Resource(int type) {
    void* r = Rd<void*>(Set(type), 0x28);
    return r && game::IsClass(r, "DSOutlineEffectComponentResource") ? r : nullptr;
}

// The look `r` in the mode of a scanned porter or MULE: seen through walls (the owner, 2026-12-26). A copy of ours, so the game's
// cargo keeps its own; it stays for the whole run, for the renderer reads it too.
constexpr std::uint8_t kOutlinePenetration = 4;  // EDSOutlineEffectMode
constexpr std::size_t kLookSize = 0xD0;
void* ThroughWalls(void* r) {
    alignas(16) static std::uint8_t copy[kLookSize];
    static void* from = nullptr;
    if (!r || r == from) return r ? copy : nullptr;
    if (!game::ReadMemory(r, copy, sizeof(copy))) return r;
    LOG("[glow] teammates' outline: mode %u -> %u, seen through walls", copy[0x20], kOutlinePenetration);
    copy[0x20] = kOutlinePenetration;
    *reinterpret_cast<std::uint32_t*>(copy + 8) += 0x100000;  // references: never freed
    from = r;
    return copy;
}

// The game's outline drawing has skinning shaders for up to 11 bones a point and takes the 13th of its 12 for a part with 12: garbage,
// and the game ends (DS2.exe+252EBD4, twice, 5 and 18 ms after a glow; load-crash-marker.md). It never outlines such a part itself; ours
// can be anything a teammate wears. That part is left out, the rest of the model glows.
constexpr unsigned kMostBones = 11;
using DrawFn = void*(__fastcall*)(void*, void*, void*, unsigned, void* part, void*);
DrawFn g_draw = nullptr;
std::atomic<unsigned> g_left_out{0};

// Render threads. The game reads the same fields right after.
unsigned BonesAPoint(const void* part) {
    const auto at = [](const void* p, std::size_t off) { return static_cast<const char*>(p) + off; };
    const auto ptr = [&](const void* p, std::size_t off) { return *reinterpret_cast<const void* const*>(at(p, off)); };
    __try {
        const void* mesh = ptr(part, 0);
        if (!(*reinterpret_cast<const std::uint16_t*>(at(ptr(mesh, 0x70), 0x30)) >> 12 & 1)) return 0;  // drawn without its bones
        const void* layout = ptr(mesh, 8);
        unsigned bones = 0;
        const int streams = *reinterpret_cast<const int*>(at(layout, 0xB8));
        for (int s = 0; s < streams && s < 4; ++s) {
            const void* format = ptr(layout, 0x18 + s * 0x28 + 0x18);
            const int n = *reinterpret_cast<const int*>(at(format, 4));
            for (int i = 0; i < n && i < 32; ++i) {
                const auto* e = reinterpret_cast<const std::uint8_t*>(at(format, 8 + i * 4));  // offset, type, how many, what
                if (e[3] == 0x10 || e[3] == 0x12 || e[3] == 0x14) bones += e[2];  // bone numbers
            }
        }
        return bones;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

void* __fastcall DrawDetour(void* a, void* b, void* outline, unsigned pass, void* part, void* c) {
    if (BonesAPoint(part) > kMostBones) {
        ++g_left_out;
        return nullptr;
    }
    return g_draw(a, b, outline, pass, part, c);
}

void* __fastcall AddDetour(void* entity, void* resource) {
    if (g_partner_scan_ms) ++g_found;
    return g_add(entity, resource);
}

void* Add(void* entity, void* resource) {
    __try {
        return g_add(entity, resource);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_broken = true;
        return nullptr;
    }
}

// The glow's own colour over its look's, the way the game does it (DS2.exe+12DD4AC): +0x50 glow, +0x60 outline, +0xAC, +0xAE.
// Each teammate in their suit's colour (the owner, 2026-12-25), at a porter's brightness. The strength still comes from the
// look's own curves, which fade it in and out.
void Paint(void* component, const float (&glow)[4], const float (&outline)[4]) {
    char* c = static_cast<char*>(component);
    __try {
        std::memcpy(c + 0x50, glow, sizeof(glow));
        std::memcpy(c + 0x60, outline, sizeof(outline));
        c[0xAC] = 1;
        c[0xAE] = 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_broken = true;
    }
}

void Colour(void* component, bodies::SuitColour suit) {
    float glow[4] = {0, 0, kGlowLevel, 1}, outline[4] = {0, 0, kOutlineLevel, 1};
    if (suit != bodies::SuitColour::blue) bodies::TintRgb(suit, kGlowLevel, glow), bodies::TintRgb(suit, kOutlineLevel, outline);
    Paint(component, glow, outline);
}

void Remove(void* entity, void* component) {
    __try {
        reinterpret_cast<RemoveFn>(game::Get().entity_remove_component)(entity, component, true);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_broken = true;
    }
}

// Everything on the bodies in these slots now: the body, the character worn over it, gear and cargo.
std::vector<void*> Parts(unsigned slots) {
    std::vector<void*> all;
    for (int slot = 1; slot < bodies::kSlots; ++slot) {
        if (!(slots >> slot & 1)) continue;
        void* body = game::BodyInSlot(slot);
        if (!body) continue;
        for (void* root : {body, castload::DressedEntity(slot)}) {
            if (!root || !game::IsKindOf(root, ".?AVEntity@@")) continue;
            all.push_back(root);
            const auto children = game::ChildEntities(root);
            all.insert(all.end(), children.begin(), children.end());
        }
    }
    std::sort(all.begin(), all.end());
    all.erase(std::unique(all.begin(), all.end()), all.end());
    return all;
}

// The slots your scan has found.
unsigned Reached(ScanReach* reach, std::int32_t yaw, unsigned long long since_scan) {
    game::WorldTransform me, at;
    void* player = game::LocalPlayerEntity();
    if (!player || !game::GetWorldTransform(player, &me)) return reach->hit;
    const unsigned before = reach->passed;
    for (int slot = 1; slot < bodies::kSlots; ++slot)
        if (void* body = game::BodyInSlot(slot); body && game::GetWorldTransform(body, &at)) reach->At(slot, me.pos, at.pos, yaw, since_scan);
    static int logged = 0;
    if (const unsigned missed = reach->passed & ~before & ~reach->hit; missed && logged < 40 && ++logged)
        LOG("[glow] your scan went another way than teammates (slots %X): they do not glow", missed);
    return reach->hit;
}

void PutOn(unsigned slots, unsigned long long since_scan) {
    void* look = Resource(kOdradekSensor);
    if (!look) return;
    static bool curves = false;
    for (std::size_t at = 0x28; !curves && at <= 0x30; at += 8) {  // how fast it fades in: the name waits for it (kFadeInMs)
        const void* curve = Rd<const void*>(look, at);
        const void* keys = Rd<const void*>(curve, 0x28);
        std::string line;
        for (int i = 0; keys && i < Rd<std::int32_t>(curve, 0x20) && i < 10; ++i) {
            char key[48];
            std::snprintf(key, sizeof(key), " %.2f s: %.2f", Rd<float>(keys, i * 0x18), Rd<float>(keys, i * 0x18 + 4));
            line += key;
        }
        LOG("[glow] strength of the %s:%s", at == 0x28 ? "outline" : "glow", line.c_str());
    }
    curves = true;
    void* const through = ThroughWalls(look);
    int people = 0, cargo = 0, failed = 0, hidden = 0;
    std::string colours;
    for (int slot = 1; slot < bodies::kSlots; ++slot) {
        if (!(slots >> slot & 1)) continue;
        const bodies::SuitColour suit = puppet::ColourInSlot(slot);
        colours += std::string(colours.empty() ? "" : ", ") + bodies::SuitColourName(suit);
        for (void* e : Parts(1u << slot)) {
            if (g_broken || g_glows.size() >= kMost) break;
            // Only what is drawn (+0xD8 its model) and has no glow of its own; Sam under a worn character is hidden.
            if (!Rd<void*>(e, 0xD8) || !game::EntityVisible(e) || game::FindComponent(e, kComponent)) continue;
            if (game::EntityHiddenOverride(e)) {
                ++hidden;
                continue;
            }
            const bool piece = game::FindComponent(e, "DSBaggageComponent") != nullptr;
            void* made = Add(e, piece ? look : through);
            if (!made || game::FindComponent(e, kComponent) != made) {
                ++failed;
                continue;
            }
            if (!piece) Colour(made, suit);
            g_glows.push_back({e, made});
            ++(piece ? cargo : people);
        }
    }
    int worn = 0, worn_glow = 0;
    for (int slot = 1; slot < bodies::kSlots; ++slot)
        if (void* d = slots >> slot & 1 ? castload::DressedEntity(slot) : nullptr) ++worn, worn_glow += game::FindComponent(d, kComponent) != nullptr;
    static int logged = 0;
    if ((people || cargo || failed) && logged < 60 && ++logged)
        LOG("[glow] teammates glow %llu ms after your scan: %d parts of bodies (%s), %d of cargo; %d hidden left out; worn characters %d, glowing %d; %d refused%s",
            since_scan, people, colours.c_str(), cargo, hidden, worn, worn_glow, failed, g_broken ? "; the game's call failed: no more glow in this run" : "");
}

void TakeOff() {
    if (g_glows.empty()) return;
    // Only from what is still on a body: anything else is gone, and its glow with it.
    const auto now = Parts(~0u);
    int off = 0;
    for (const Glow& g : g_glows)
        if (!g_broken && std::binary_search(now.begin(), now.end(), g.entity) && game::FindComponent(g.entity, kComponent) == g.component)
            Remove(g.entity, g.component), ++off;
    static int logged = 0;
    if (logged < 60 && ++logged) LOG("[glow] the glow is off again: %d of %zu", off, g_glows.size());
    g_glows.clear();
}

// Which glows the people near you have a moment after your scan: each kind once, for the porters' blue.
void LogPeople() {
    std::erase_if(g_people, [](void* e) { return !game::IsKindOf(e, ".?AVEntity@@"); });
    game::WorldTransform me, at;
    void* player = game::LocalPlayerEntity();
    if (!player || !game::GetWorldTransform(player, &me)) return;
    static std::vector<std::string> seen;
    for (void* e : g_people) {
        if (!game::GetWorldTransform(e, &at)) continue;
        const double d = std::hypot(at.pos[0] - me.pos[0], at.pos[1] - me.pos[1], at.pos[2] - me.pos[2]);
        if (d > 150) continue;
        const void* c = game::FindComponent(e, kComponent);
        if (!c || !Rd<std::uint8_t>(c, 0xAF)) continue;
        const void* r = Rd<const void*>(c, 0x30);
        const bool own = Rd<std::uint8_t>(c, 0xAE) != 0;  // the component's colours, not its look's
        const void* from = own ? c : r;
        const std::size_t outline = own ? 0x60 : 0x70, glow = own ? 0x50 : 0x80;
        char look[200];
        std::snprintf(look, sizeof(look), "mode %u, outline %.2f %.2f %.2f, glow %.2f %.2f %.2f, %s, colour curves %s", Rd<std::uint8_t>(r, 0x20),
                      Rd<float>(from, outline), Rd<float>(from, outline + 4), Rd<float>(from, outline + 8), Rd<float>(from, glow),
                      Rd<float>(from, glow + 4), Rd<float>(from, glow + 8), own ? "set on it" : "its look's",
                      Rd<const void*>(r, 0x38) || Rd<const void*>(r, 0x50) ? "yes" : "no");
        if (seen.size() >= 40 || std::find(seen.begin(), seen.end(), look) != seen.end()) continue;
        seen.push_back(look);
        LOG("[glow] someone %.0f m away glows: %s: %s", d, look, game::PartSignature(e).substr(0, 400).c_str());
    }
}

// What a teammate's scan marked in your game: cargo the game outlined since, people whose glow is on.
void LogPartnerScan() {
    std::erase_if(g_people, [](void* e) { return !game::IsKindOf(e, ".?AVEntity@@"); });
    int people = 0;
    for (void* e : g_people) {
        const void* c = game::FindComponent(e, kComponent);
        people += c && Rd<std::uint8_t>(c, 0xAF);
    }
    static int logged = 0;
    if (logged < 60 && ++logged) LOG("[glow] a teammate's scan marked in your game: %d outlines on cargo, %d people lit", g_found.load(), people);
}
}  // namespace

bool Whiten(void* entity) {
    void* c = g_broken ? nullptr : game::FindComponent(entity, kComponent);
    if (c) Paint(c, {kGlowLevel, kGlowLevel, kGlowLevel, 1}, {kOutlineLevel, kOutlineLevel, kOutlineLevel, 1});
    return c != nullptr;
}

void MarkBts(const std::vector<std::uint64_t>& ids) {
    if (g_broken) return;
    std::erase_if(g_bt_glows, [&](const Glow& g) {
        if (std::find(ids.begin(), ids.end(), g.bt) != ids.end()) return false;
        // Its parts go with it: once the game has no BT of this id, nothing is left to take the outline off.
        if (game::EntityFromId(g.bt) && game::IsKindOf(g.entity, ".?AVEntity@@") && game::FindComponent(g.entity, kComponent) == g.component)
            Remove(g.entity, g.component);
        return true;
    });
    void* look = nullptr;
    for (const std::uint64_t id : ids) {
        if (g_broken || g_bt_glows.size() >= kMost) return;
        if (std::any_of(g_bt_glows.begin(), g_bt_glows.end(), [&](const Glow& g) { return g.bt == id; })) continue;
        void* bt = game::EntityFromId(id);
        if (!bt || (!look && !(look = Resource(kOdradekSensor)))) continue;
        std::vector<void*> parts = game::ChildEntities(bt);
        parts.insert(parts.begin(), bt);
        int models = 0, drawn = 0, lit = 0;
        for (void* e : parts) {
            if (!Rd<void*>(e, 0xD8)) continue;
            ++models, drawn += game::EntityVisible(e);
            if (g_broken || game::FindComponent(e, kComponent)) continue;
            void* made = Add(e, look);
            if (!made || game::FindComponent(e, kComponent) != made) continue;
            Paint(made, {4.95f, 0.08f, 0.03f, 1}, {4.95f, 0.08f, 0.03f, 1});  // a scanned MULE's red
            g_bt_glows.push_back({e, made, id});
            ++lit;
        }
        static std::vector<std::uint64_t> s_told;  // a BT without a model is tried again: its line comes once
        if (s_told.size() < 60 && std::find(s_told.begin(), s_told.end(), id) == s_told.end()) {
            s_told.push_back(id);
            LOG("[glow] BT %016llX outlined in red: %d of its %d models (%d drawn now, %zu parts)", id, lit, models, drawn, parts.size());
        }
    }
}

void NotePartnerScan() { g_found = 0, g_partner_scan_ms = GetTickCount64(); }

void Install() {
    const auto& a = game::Get();
    g_broken = !a.outline_add || !a.outline_config_global || !a.entity_remove_component || !a.outline_draw ||
               !hooks::Create("outline_draw", reinterpret_cast<DrawFn>(a.outline_draw), &DrawDetour, &g_draw) ||
               !hooks::Create("outline_add", reinterpret_cast<AddFn>(a.outline_add), &AddDetour, &g_add);
    LOG("[glow] the game's scan glow on teammates: %s", g_broken ? "off (an address is missing)" : "ready");
}

void NoteEntity(void* entity) {
    if (!game::FindComponent(entity, kComponent)) return;
    if (g_people.size() >= 256) g_people.erase(g_people.begin());
    g_people.push_back(entity);
}

void Tick(bool on, bool scanned, std::int32_t yaw, unsigned long long now) {
    static unsigned long long next = 0, scan = 0, look_at = 0;
    static unsigned reached = 0;
    static ScanReach reach;
    if (g_broken) return;
    static bool told = false;
    if (!told && g_left_out) told = true, LOG("[glow] a part with 12 bones a point is left out of the outline: the game cannot draw one");
    if (const auto at = g_partner_scan_ms.load(); at && now >= at + 2500) g_partner_scan_ms = 0, LogPartnerScan();
    if (scanned) scan = now, look_at = now + 2100;  // the wave is 150 m away by then
    if (look_at && now >= look_at) look_at = 0, LogPeople();
    if (!on || scanned) TakeOff(), reached = 0, reach = {};  // a new scan: they glow again when its wave arrives
    if (!on || !scan) return;
    const unsigned slots = Reached(&reach, yaw, now - scan);
    if (!slots || (slots == reached && now < next)) return;
    reached = slots;
    next = now + 500;  // a piece picked up or a part made meanwhile
    PutOn(slots, now - scan);
}

}  // namespace ds2coop::scanglow
