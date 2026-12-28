// Includes code from Stranded Together 2 by TrollTaylor, https://github.com/TrollTaylor/stranded-together-2
// Copyright (C) 2026 TrollTaylor and contributors, GPL-3.0. Used here, changed for this mod: Tomorrow's suit (players_suit.cpp, players_suit_rules.hpp). Details: THIRD-PARTY-NOTICES.txt.
#include "mod/tomorrowsuit.hpp"

#include <windows.h>

#include <array>
#include <cstring>
#include <map>

#include "mod/game.hpp"
#include "mod/log.hpp"
#include "mod/outfit.hpp"

namespace ds2coop::tomorrowsuit {
namespace {

using Guid = std::array<std::uint64_t, 2>;

constexpr std::uint32_t kColour = 211533159, kPattern = 1425922776;                 // of the suits' shader, the same for Sam and Tomorrow
constexpr std::uint32_t kHoods[] = {0x353A946A, 0x506236FC};                        // up, down
constexpr std::uint32_t kParts[] = {0x6D95B8DD, 0x369142ED, 0x353A946A, 0x069C0378, 0x2D88FC99, 0x506236FC, 0x73207A14};
struct Names { std::int32_t count = 0, room = 0; const std::uint32_t* names = nullptr; };  // the engine's array
constexpr Names kNames{static_cast<std::int32_t>(std::size(kParts)), static_cast<std::int32_t>(std::size(kParts)), kParts};

// The game's own changes to Sam's suit (ArtPartsVariationResource), by the pattern's number.
constexpr Guid kChanges[kPatterns] = {
    {}, {0x774d71f0129e1ecb, 0x95592bab25cfb5b0}, {0x154c0f888877f537, 0x61ba047a1f3531b9}, {0x6f4d5388d2259ad7, 0x92ffaa0f3d0327a1},
    {0xfd43af1232b0dfe2, 0x5fb831d33991be80}, {0x5141ae94445ef64b, 0xf9aab1e34e5ccaa4}, {0xba4de6ac7ce58562, 0xff260d067e7d58ad},
    {0x6048f80dd8896737, 0x0b633c084bd0a2a0}, {0x8b46920bcb6028a0, 0x3a7dcd598e53f0b1}, {0x7b4a75eeb36123e7, 0x7c6ff467b1576ea6},
    {0x574cc11d5e114e40, 0x349564c003c0ddb3}, {0x4940d25bfb452a68, 0x46d6b7da38f11189}, {0x90469d848b8e3124, 0x45fbe2eda19e168c},
    {0x8444038c67359c3b, 0xd12ffee78387e787}, {0x9f4d5a2ab7681b82, 0x4dd121d702c1268d}};

template <class T>
T Rd(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}

using SetVariableFn = void(__fastcall*)(void* parts, const std::uint32_t* id, const float* value, std::int32_t count, const std::uint32_t* part);
using ReplaceFn = void(__fastcall*)(void* drawable, void* parts, const Names* names, const void* node, void* set);
using RestoreFn = void(__fastcall*)(void* drawable, void* parts, const Names* names, const void* node);
using FindFn = char*(__fastcall*)(void*, const Guid*);

struct Worn {
    bool done = false, told = false;
    Dress as;
    const void* node = nullptr;   // the pattern's textures put in there
    unsigned long long next = 0;  // when a pattern not loaded is looked for again
};
std::map<Guid, Worn> g_worn;  // by the made entity's own number
bool g_off = false;

// The change names parts of Sam's suit: its textures, for the item with the most parts (the other one is for the gloves).
char* PatternItem(std::uint8_t pattern) {
    char* change = reinterpret_cast<FindFn>(game::Get().find_object)(nullptr, &kChanges[pattern]);
    if (!change || !game::IsClass(change, "ArtPartsVariationResource")) return nullptr;
    char* const* list = Rd<char* const*>(change, 0x48);
    for (std::int32_t i = 0, n = Rd<std::int32_t>(change, 0x40); list && i < n && i < 16; ++i)
        if (char* item = Rd<char*>(list, std::size_t(i) * 8); Rd<void*>(item, 0x28) && Rd<std::int32_t>(item, 0x30) >= 8) return item;
    return nullptr;
}

bool Put(void* parts, Worn& w, const Dress& want, char* item) {
    const auto& a = game::Get();
    __try {
        if (w.node) reinterpret_cast<RestoreFn>(a.parts_restore_textures)(nullptr, parts, &kNames, w.node), w.node = nullptr;
        if (item) {
            reinterpret_cast<ReplaceFn>(a.parts_replace_textures)(nullptr, parts, &kNames, item + 0x20, *reinterpret_cast<void**>(item + 0x28));
            w.node = item + 0x20;
        }
        const auto variable = [&](std::uint32_t id, float value, std::uint32_t part) {  // part 0: all of them
            const float v[4] = {value};
            reinterpret_cast<SetVariableFn>(a.parts_set_variable)(parts, &id, v, 1, &part);
        };
        variable(kColour, want.colour, 0);
        for (const std::uint32_t hood : kHoods) variable(kColour, want.hood, hood);
        variable(kPattern, want.pattern ? 1.0f : 0.0f, 0);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}  // namespace

void Tick(void* made, void* player, unsigned long long now) {
    const auto& a = game::Get();
    if (g_off || !a.parts_set_variable || !a.parts_replace_textures || !a.parts_restore_textures || !a.find_object) return;
    void* parts = Rd<void*>(made, 0xD8);
    game::Look look;
    if (!parts || !game::ReadLook(player, &look)) return;
    const Guid id = Rd<Guid>(made, 0x10);
    if (g_worn.size() > 32 && !g_worn.count(id)) g_worn.clear();
    Worn& w = g_worn[id];
    const Dress want = DressFor(look.camo, look.skeleton);
    if ((w.done && w.as == want) || now < w.next) return;
    char* item = want.pattern ? PatternItem(want.pattern) : nullptr;
    if (want.pattern && !item) {  // comes with Sam's suit, which the player wears below
        if (!w.told) LOG("[suit] Tomorrow's: pattern %u is not loaded yet: looked for each second", want.pattern);
        w.told = true, w.next = now + 1000;
        return;
    }
    if (!Put(parts, w, want, item)) {
        g_off = true;
        LOG("[suit] Tomorrow's: a game call FAULTED: her suit stays as it is for this run");
        return;
    }
    w.as = want, w.done = true, w.told = false, w.next = 0;
    LOG("[suit] Tomorrow's %p: pattern %u, colour %u, hood %u, as the player's Sam (pattern %u, colour %u)", made, want.pattern, want.colour, want.hood, look.camo,
        look.skeleton);
}

}  // namespace ds2coop::tomorrowsuit
