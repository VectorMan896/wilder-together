#include "mod/gearlights.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "mod/game.hpp"
#include "mod/log.hpp"

namespace ds2coop::gearlights {
namespace {

// A model's art parts (entity+0xD8): +0x30 its resource (+0x88 parts, +0x90 their name hashes), +0x58 the parts' switches (0x30
// each: +8 the entity drawn, +0x28 the mesh), +0xA0 the values set on it (+0x50 count, +0x58 entries of 0x28: +0 part, +4 name,
// +0xC value). A part of 0 is the whole model.
constexpr std::uint32_t kLightColour = 0x58E13A70;  // Incandescence_Color
// Other names the game's materials have for it (docs/re/gear-lights.md, I); a material without the name takes no notice.
constexpr std::uint32_t kLineColour = 0x1A268AAB, kLightColour2 = 0x6F931361, kEmissiveColour = 0x7E520277;
constexpr std::uint32_t kIntensity = 0x2B11751D;  // Incandescence_Intensity

template <class T>
T Rd(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}

struct Rgba {
    float v[4] = {};
    bool operator==(const Rgba& o) const { return std::memcmp(v, o.v, 12) == 0; }  // the game keeps no fourth number
};

// The light colour set on a part; false: none is.
bool Get(void* art, std::uint32_t part, std::uint32_t name, Rgba* out) {
    void* values = Rd<void*>(art, 0xA0);
    const int n = Rd<int>(values, 0x50);
    const char* e = Rd<const char*>(values, 0x58);
    for (int i = 0; e && i < n && i < 1024; ++i, e += 0x28)
        if (Rd<std::uint32_t>(e, 0) == part && Rd<std::uint32_t>(e, 4) == name) return *out = Rd<Rgba>(e, 0xC), true;
    return false;
}

using AddFn = void(__fastcall*)(void* art, const std::uint32_t* name, const void* value, std::uint32_t kind, const std::uint32_t* part);
bool Add(void* entity, void* art, std::uint32_t part, std::uint32_t name, const Rgba& to) {
    auto* lock = reinterpret_cast<CRITICAL_SECTION*>(static_cast<char*>(entity) + 0x2A8);  // the game sets them under it
    bool ok = false;
    EnterCriticalSection(lock);
    __try {
        reinterpret_cast<AddFn>(game::Get().art_value_add)(art, &name, to.v, 3, &part);  // 3: four floats
        ok = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    LeaveCriticalSection(lock);
    return ok;
}

struct Light {
    void* entity;
    std::uint32_t part;
    const char* what;
    std::uint32_t name = kLightColour;
};

// What a kind of thing on you is made of and the values the game has set on it, once a kind (log only): where to look for a light
// that keeps its own colour.
void LogKind(void* e) {
    static std::set<std::pair<std::uint64_t, std::uint64_t>> s_seen;
    const auto key = Rd<std::pair<std::uint64_t, std::uint64_t>>(Rd<void*>(Rd<void*>(e, 0x68), 0), 0x10);
    if (s_seen.size() >= 60 || !s_seen.insert(key).second) return;
    std::string parts, values;
    const int n = Rd<int>(e, 0xA0);
    for (int i = 0; i < n && i < 64; ++i) parts += std::string(" ") + game::ClassName(Rd<void*>(Rd<void*>(e, 0xA8), 8 * std::size_t(i)));
    void* set = Rd<void*>(Rd<void*>(e, 0xD8), 0xA0);
    const char* v = Rd<const char*>(set, 0x58);
    for (int i = 0; v && i < Rd<int>(set, 0x50) && i < 24; ++i, v += 0x28) {
        char one[96];
        const Rgba c = Rd<Rgba>(v, 0xC);
        std::snprintf(one, sizeof(one), " %08X:%08X=%.2f/%.2f/%.2f", Rd<std::uint32_t>(v, 0), Rd<std::uint32_t>(v, 4), c.v[0], c.v[1], c.v[2]);
        values += one;
    }
    LOG("[lights] on you: %016llX %s:%s; set on it:%s", static_cast<unsigned long long>(key.first), game::ClassName(e), parts.c_str(),
        values.empty() ? " nothing" : values.c_str());
}

void Collect(void* player, std::vector<Light>& out) {
    for (void* e : game::ChildEntities(player)) {
        if (game::FindComponent(e, "DSRealizedBaggageComponent")) {
            out.push_back({e, 0, "cargo"});
        } else if (game::FindComponent(e, "DSBaggageBindEffectComponent")) {
            // The grid in the air round the cargo: a backpack upgrade. The game sets how bright each of its parts is, never the colour.
            for (const std::uint32_t name : {kLightColour, kLineColour, kLightColour2, kEmissiveColour}) out.push_back({e, 0, "cargo grid", name});
            void* set = Rd<void*>(Rd<void*>(e, 0xD8), 0xA0);
            const char* v = Rd<const char*>(set, 0x58);
            for (int i = 0; v && i < Rd<int>(set, 0x50) && i < 256; ++i, v += 0x28)
                if (Rd<std::uint32_t>(v, 4) == kIntensity && Rd<std::uint32_t>(v, 0)) out.push_back({e, Rd<std::uint32_t>(v, 0), "cargo grid"});
        } else if (game::IsKindOf(e, ".?AVDSWeaponEntity@@") && game::FindComponent(e, "DSConstructionBehaviorComponent")) {
            // [I] A PCC, on the arm, the back or in the hand: a weapon to the game, not cargo.
            for (const std::uint32_t name : {kLightColour, kLightColour2, kEmissiveColour}) out.push_back({e, 0, "PCC", name});
        }
        LogKind(e);
    }
    if (void* pod = game::EquipmentEntity(player, 2)) out.push_back({pod, 0, "BB pod"});
    if (void* pack = game::EquipmentEntity(player, 0)) out.push_back({pack, 0, "backpack"});
    // The exoskeleton is drawn as parts 0x1A..0x22 of the player's own model, each on a cover entity.
    void* mc = Rd<void*>(player, 0x5720);
    void* art = Rd<void*>(player, 0xD8);
    void* res = Rd<void*>(art, 0x30);
    const char* parts = Rd<const char*>(art, 0x58);
    const int n = (std::min)(Rd<int>(res, 0x88), 1024);
    const auto* names = Rd<const char*>(res, 0x90);
    std::vector<void*> covers;
    for (int k = 0x1A; mc && parts && k <= 0x22; ++k) {
        const int i = Rd<int>(mc, 0x58 + 8 * k);
        void* cover = i >= 0 && i < n && Rd<std::uint8_t>(parts, 0x30 * std::size_t(i) + 0x2D) ? Rd<void*>(parts, 0x30 * std::size_t(i) + 8) : nullptr;
        if (cover && cover != player && game::IsClass(cover, "CoverModelEntity")) covers.push_back(cover);
    }
    for (int i = 0; !covers.empty() && names && i < n; ++i)
        if (Rd<int>(parts, 0x30 * std::size_t(i) + 0x28) >= 0 &&
            std::find(covers.begin(), covers.end(), Rd<void*>(parts, 0x30 * std::size_t(i) + 8)) != covers.end())
            out.push_back({player, Rd<std::uint32_t>(names, 4 * std::size_t(i)), "exoskeleton"});
}

}  // namespace

void Tint(void* player, int slot, bodies::SuitColour colour, ULONGLONG now) {
    static ULONGLONG s_next[bodies::kSlots] = {};
    static bool s_off = false;
    if (s_off || !player || !game::Get().art_value_add || now < s_next[slot]) return;
    s_next[slot] = now + 500;
    static std::map<std::tuple<void*, std::uint32_t, std::uint32_t>, Rgba> s_added[bodies::kSlots];  // by model, part and name
    auto& added = s_added[slot];
    std::map<std::tuple<void*, std::uint32_t, std::uint32_t>, Rgba> keep;
    Rgba want{{0.10f, 0.25f, 1.f, 1.f}};  // the game's blue, for when another colour was there before
    if (colour != bodies::SuitColour::blue) bodies::TintRgb(colour, 1.f, want.v);
    std::vector<Light> lights;
    Collect(player, lights);
    std::map<std::string, std::pair<int, int>> count;  // what -> in the colour, the game's own
    for (const Light& l : lights) {
        void* art = Rd<void*>(l.entity, 0xD8);
        if (!game::IsKindOf(l.entity, ".?AVEntity@@") || !art || Rd<void*>(art, 0x48) != l.entity) continue;
        Rgba have;
        const bool set = Get(art, l.part, l.name, &have);
        const auto f = added.find({art, l.part, l.name});
        const bool ours = f != added.end() && set && f->second == have;
        if (set && !ours) {  // the game gives this one its colour (the battery's, already the player's)
            ++count[l.what].second;
            continue;
        }
        if (!ours && colour == bodies::SuitColour::blue) continue;  // blue as it is
        if (!(ours && have == want) && !Add(l.entity, art, l.part, l.name, want)) {
            s_off = true;
            LOG("[lights] giving a light its colour failed: off until the game is started again");
            return;
        }
        if (Get(art, l.part, l.name, &have) && have == want) keep[{art, l.part, l.name}] = want, ++count[l.what].first;
    }
    added.swap(keep);
    static std::string s_said[bodies::kSlots];
    static int s_lines = 0;
    std::string said;
    for (const auto& [what, n] : count) said += " " + std::string(what) + " " + std::to_string(n.first) + " (" + std::to_string(n.second) + " by the game)";
    if (said == s_said[slot] || s_lines >= 60) return;
    s_said[slot] = said, ++s_lines;
    LOG("[lights] %s, colour %.2f %.2f %.2f on:%s", slot ? "a partner" : "you", want.v[0], want.v[1], want.v[2], said.empty() ? " nothing" : said.c_str());
}

}  // namespace ds2coop::gearlights
