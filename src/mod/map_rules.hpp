// Includes code from Stranded Together 2 by TrollTaylor, https://github.com/TrollTaylor/stranded-together-2
// Copyright (C) 2026 TrollTaylor and contributors, GPL-3.0. Used here, changed for this mod: the map icon rules (map_rules.hpp). Details: THIRD-PARTY-NOTICES.txt.
#pragma once
// What the other players' icons and routes on the map need no game for (markers.cpp; docs/re/map-markers.md), so the tests can check it.
// Adapted from Stranded Together 2 v0.3.0 (native/mod/features/map_rules.hpp), Copyright (C) 2026 TrollTaylor and contributors, GPL-3.0:
// see THIRD-PARTY-NOTICES.txt. From there: the ids that carry the picture, the entry to the marker lookup, the map modes without icons,
// how markers take turns, the limits. Changed 2026-12-27: our marker message, one continent only, no markers that came with a copied world.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "net/markers.hpp"
#include "net/pose.hpp"

namespace ds2coop::map_rules {

using net::MarkerPoint;
constexpr std::size_t kSlots = 100, kSlotSize = 0x70;  // the game's own markers: 5 sets of 20
constexpr unsigned kLastNumber = 10;                   // kind 1..10 has a picture; 0 is a bend of a route, without an icon

// Your own markers on map `here`, by set and point. A slot: +0x10 f32 x y z, +0x2A u16 area (0xFFFF: the present one), +0x30 bit 0 in use,
// +0x41 waits for its height (no icon meanwhile), +0x60 set, +0x61 point, +0x62 kind.
inline std::vector<MarkerPoint> Own(const std::uint8_t* pool, std::uint16_t here) {
    std::vector<MarkerPoint> out;
    for (std::size_t i = 0; i < kSlots; ++i) {
        const std::uint8_t* m = pool + i * kSlotSize;
        MarkerPoint p;
        std::uint16_t area;
        std::memcpy(p.pos, m + 0x10, sizeof(p.pos));
        std::memcpy(&area, m + 0x2A, sizeof(area));
        p.set = m[0x60], p.point = m[0x61], p.kind = m[0x62];
        const bool place = std::all_of(p.pos, p.pos + 3, [](float v) { return std::fabs(v) < 1e5f; });  // false for NaN
        if (!(m[0x30] & 1) || m[0x41] || p.set >= net::kMarkerSets || p.point >= net::kMarkerPoints || !place || net::OtherMap(area, here)) continue;
        out.push_back(p);
    }
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.set != b.set ? a.set < b.set : a.point < b.point; });
    if (out.size() > net::kMarkersMax) {  // not all fit in the message: single markers before routes
        std::size_t n[net::kMarkerSets] = {};
        for (const auto& p : out) ++n[p.set];
        std::stable_partition(out.begin(), out.end(), [&](const auto& p) { return n[p.set] == 1; });
    }
    return out;
}

// Where another player is on the map. In a scene or the private room their character is somewhere else: the last place stays.
struct Place {
    double pos[3] = {};
    bool known = false;
};
inline void See(Place& p, const net::Pose& pose, bool in_room) {
    if (!(pose.flags & net::Pose::kHasEntity)) p.known = false;  // loading, or on another continent
    else if (!(pose.flags & net::Pose::kInCutscene) && !in_room) std::copy(pose.pos, pose.pos + 3, p.pos), p.known = true;
}

// The game puts none of the player's markers on the map in the other modes. `more`: the word at map data +0x30.
constexpr bool ModeHasIcons(std::uint8_t mode, std::uint32_t more) {
    if (mode == 7 || mode == 9) return more >> 5 & 1;
    return mode > 32 || !(0x103010405ull >> mode & 1);
}

// All the picture needs is in the id, and another picture is another id: the game keeps a picture as long as the id stays.
constexpr std::uint64_t kPinTag = 0x575432, kPlayerTag = 0x575431;
constexpr std::uint64_t PinId(int player, unsigned set, unsigned number, unsigned point) {
    return kPinTag << 40 | std::uint64_t(player & 0xFF) << 24 | std::uint64_t(set) << 16 | std::uint64_t(number) << 8 | point;
}
constexpr bool IsPin(std::uint64_t id) { return id >> 40 == kPinTag; }
constexpr std::uint64_t PlayerId(int player) { return kPlayerTag << 40 | std::uint64_t(player & 0xFF); }
constexpr bool IsPlayer(std::uint64_t id) { return id >> 40 == kPlayerTag; }
constexpr unsigned kPictures = net::kMarkerSets * (kLastNumber + 1);
constexpr unsigned PictureOf(std::uint64_t id) {  // set * 11 + number; number 0: the letter alone
    return static_cast<unsigned>(std::min<std::uint64_t>(id >> 16 & 0xFF, net::kMarkerSets - 1) * (kLastNumber + 1) +
                                 std::min<std::uint64_t>(id >> 8 & 0xFF, kLastNumber));
}

// The entry to the game's lookup of a marker (marker_find). Its callers rely on every register but rax, rcx, r9 and r10 being as before, which
// no C++ function promises (hook_safety.py names it). So this code asks "a player's marker, and an id of ours?" with rax alone. Yes: `ours`
// answers, for the one caller that asks for this kind and needs no register afterwards. No: on to the game's, whose address is in *original.
inline std::vector<std::uint8_t> Gate(const void* original, const void* ours) {
    std::vector<std::uint8_t> c = {0x80, 0xFA, 0x03, 0x75, 0x1A,               // cmp dl, 3; jne game
                                   0x4C, 0x89, 0xC0, 0x48, 0xC1, 0xE8, 0x28,   // mov rax, r8; shr rax, 40
                                   0x3D, 0x32, 0x54, 0x57, 0x00, 0x75, 0x0C};  // cmp eax, kPinTag; jne game
    const auto jump = [&](const void* p, std::uint8_t how) {                   // mov rax, p; jmp rax (E0) or jmp [rax] (20)
        const auto v = reinterpret_cast<std::uint64_t>(p);
        c.insert(c.end(), {0x48, 0xB8});
        for (int i = 0; i < 8; ++i) c.push_back(static_cast<std::uint8_t>(v >> i * 8));
        c.insert(c.end(), {0xFF, how});
    };
    jump(ours, 0xE0);
    jump(original, 0x20);  // game:
    return c;
}
static_assert(kPinTag == 0x575432);  // in Gate's bytes

inline std::string Title(const std::string& name, unsigned set, unsigned number) {
    return name + " - " + static_cast<char>('A' + set) + (number ? std::to_string(number) : "");
}

// What is shown of the others' markers. A set of one point is a marker (its letter), of more a route.
struct Theirs {
    int player = 0;
    std::vector<MarkerPoint> points;  // by set and point, as Own gives them
};
struct Pin {
    int player = 0;
    unsigned number = 0;
    MarkerPoint at;
    std::uint64_t id() const { return PinId(player, at.set, number, at.point); }
};
struct Choice {
    std::vector<Pin> pins;
    std::vector<std::vector<MarkerPoint>> lines;
};
constexpr std::size_t kMostPins = 64;  // the map takes 256 icons, and ours come before the game's own
constexpr std::size_t kMostInHud = 20;

inline std::vector<std::vector<MarkerPoint>> Sets(const std::vector<MarkerPoint>& points) {
    std::vector<std::vector<MarkerPoint>> out(net::kMarkerSets);
    for (const auto& p : points)
        if (p.set < net::kMarkerSets) out[p.set].push_back(p);
    for (auto& s : out) std::sort(s.begin(), s.end(), [](const auto& a, const auto& b) { return a.point < b.point; });
    return out;
}
// The same places; the height can come later. In any set: an older build put a partner's into another one.
inline bool Alike(const std::vector<MarkerPoint>& a, const std::vector<MarkerPoint>& b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const auto& x, const auto& y) {
        return std::hypot(x.pos[0] - y.pos[0], x.pos[1] - y.pos[1]) < 0.5f;
    });
}
// What is on the map already is not shown again. Single markers come first, then the points of routes, and the players take turns.
inline Choice Choose(const std::vector<Theirs>& all, const std::vector<MarkerPoint>& own, std::size_t most = kMostPins) {
    Choice c;
    std::vector<std::vector<MarkerPoint>> shown = Sets(own);
    std::vector<std::vector<Pin>> single(all.size()), route(all.size());
    for (std::size_t p = 0; p < all.size(); ++p)
        for (auto& set : Sets(all[p].points)) {
            if (set.empty() || std::any_of(shown.begin(), shown.end(), [&](const auto& s) { return Alike(s, set); })) continue;
            const bool lone = set.size() == 1;
            for (const auto& m : set)
                if (m.kind) (lone ? single : route)[p].push_back({all[p].player, lone ? 0u : std::min<unsigned>(m.kind, kLastNumber), m});
            if (!lone) c.lines.push_back(set);
            shown.push_back(std::move(set));
        }
    for (const auto* kind : {&single, &route})
        for (std::size_t i = 0; i < net::kMarkerSets * net::kMarkerPoints; ++i)
            for (const auto& list : *kind)
                if (i < list.size() && c.pins.size() < most) c.pins.push_back(list[i]);
    return c;
}
// Single markers, then the nearest points of routes.
inline std::vector<Pin> ForHud(std::vector<Pin> pins, const double from[3]) {
    const auto away = [&](const Pin& p) { return p.number ? std::hypot(p.at.pos[0] - from[0], p.at.pos[1] - from[1]) : -1; };
    std::stable_sort(pins.begin(), pins.end(), [&](const Pin& a, const Pin& b) { return away(a) < away(b); });
    if (pins.size() > kMostInHud) pins.resize(kMostInHud);
    return pins;
}

}  // namespace ds2coop::map_rules
