#include "mod/fxprobe.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>

#include "mod/game.hpp"
#include "mod/log.hpp"

namespace ds2coop::fxprobe {
namespace {

template <class T>
T Rd(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}

struct Seen {
    unsigned long long at = 0;  // when it was noted
    bool listed = false;
    std::string state;  // a board's last logged state
    std::string running;  // the last logged effects
};
std::map<void*, Seen> g_seen;  // game thread only
int g_lines = 0;

bool IsBoard(const void* e) { return game::IsClass(e, "DSVehicleCoffin"); }
bool IsBody(const void* e) { return game::IsKindOf(e, ".?AVDSPlayerEntity@@"); }

// The collection CallEffect (0x33B820) uses: [entity+0xD8]+0xA8; +8 its resource, whose +0x18 is {count, list}; each
// entry's name at +0x20.
void List(const void* entity, const char* what) {
    const void* data = Rd<void*>(entity, 0xD8);
    const void* entries = Rd<void*>(Rd<void*>(data, 0xB0), 0x18);
    const auto n = std::clamp(Rd<std::int32_t>(entries, 0), 0, 1024);
    const void* list = Rd<void*>(entries, 8);
    LOG("[fx] %s %p (%s): %d named effects", what, entity, game::ClassName(entity), n);
    std::string line;
    for (std::int32_t i = 0; i < n; ++i) {
        const void* text = Rd<void*>(Rd<void*>(list, i * std::size_t{8}), 0x20);
        line += ' ';
        for (std::size_t k = 0; k < 80; ++k) {
            const char c = Rd<char>(text, k);
            if (c < 0x21 || c > 0x7E) break;
            line += c;
        }
        if (line.size() > 700 || i + 1 == n) LOG("[fx]   to %d:%s", i, line.c_str()), line.clear();
    }
}

// DSVehicleCoffin: +0x1268 the action asked of it, +0x126C its hide stage, and the counts of running effects: +0x11C8
// moving, +0x11D8 hide_tar, +0x11E8 hide_tar (the other caller), +0x1228 down / hard landing; +0x1270 over water.
void Board(const void* e, Seen& s) {
    char now[200];
    std::snprintf(now, sizeof(now), "action %d, hide stage %u, effects: move %d (water %u), hide_tar %d / %d, down %d",
                  Rd<std::int32_t>(e, 0x1268), Rd<std::uint8_t>(e, 0x126C), Rd<std::int32_t>(e, 0x11C8), Rd<std::uint8_t>(e, 0x1270),
                  Rd<std::int32_t>(e, 0x11D8), Rd<std::int32_t>(e, 0x11E8), Rd<std::int32_t>(e, 0x1228));
    if (s.state == now) return;
    s.state = now;
    if (g_lines < 600) ++g_lines, LOG("[fx] board %p: %s", e, now);
}

// The effects running on an entity now, by the names of its own list. An EffectComponent's resource is +0x30; a list entry's
// is +0x70, or, for a group, those of its children (+0x70 count, +0x78 entries).
void Running(const void* e, const char* what, Seen& s) {
    const auto n = std::clamp(Rd<std::int32_t>(e, 0xA0), 0, 512);
    const void* parts = Rd<void*>(e, 0xA8);
    std::map<const void*, int> on;
    for (int i = 0; i < n; ++i)
        if (const void* c = Rd<void*>(parts, i * std::size_t{8}); c && game::IsClass(c, "EffectComponent")) ++on[Rd<void*>(c, 0x30)];
    std::string now;
    if (!on.empty()) {
        const void* entries = Rd<void*>(Rd<void*>(Rd<void*>(e, 0xD8), 0xB0), 0x18);
        const auto count = std::clamp(Rd<std::int32_t>(entries, 0), 0, 1024);
        const void* list = Rd<void*>(entries, 8);
        for (int i = 0; i < count; ++i) {
            const void* entry = Rd<void*>(list, i * std::size_t{8});
            int hits = 0;
            const auto take = [&](const void* one) {
                if (const auto it = on.find(Rd<void*>(one, 0x70)); it != on.end()) hits += it->second;
            };
            if (game::IsClass(entry, "ArtPartsEffectGroupResource")) {
                const auto children = std::clamp(Rd<std::int32_t>(entry, 0x70), 0, 64);
                for (int k = 0; k < children; ++k) take(Rd<void*>(Rd<void*>(entry, 0x78), k * std::size_t{8}));
            } else if (game::IsClass(entry, "ArtPartsEffectResource")) take(entry);
            if (!hits) continue;
            char name[64]{};
            game::ReadMemory(Rd<void*>(entry, 0x20), name, sizeof(name) - 1);
            now += " " + std::to_string(i + 1) + ":" + name;
        }
    }
    if (s.running == now) return;
    s.running = now;
    if (g_lines < 600) ++g_lines, LOG("[fx] %s %p runs:%s", what, e, now.empty() ? " nothing" : now.c_str());
}

}  // namespace

void* Board() {
    for (const auto& [e, s] : g_seen)
        if (IsBoard(e)) return e;
    return nullptr;
}

void NoteEntity(void* entity) {
    if (IsBoard(entity) || IsBody(entity)) g_seen[entity] = {};
}

void Tick(void* local_entity, unsigned long long now_ms) {
    static bool s_loading = false;
    const bool loading = game::ReadGameState().loading;
    if (loading && !s_loading) g_seen.clear();  // the load frees them
    s_loading = loading;
    static unsigned long long s_next = 0;
    if (!local_entity || loading || now_ms < s_next) return;
    s_next = now_ms + 100;
    g_seen.try_emplace(local_entity);
    for (auto it = g_seen.begin(); it != g_seen.end();) {
        auto& [e, s] = *it;
        const bool board = IsBoard(e);
        if (!board && !IsBody(e)) {  // freed
            it = g_seen.erase(it);
            continue;
        }
        if (!s.at) s.at = now_ms;
        if (!s.listed && now_ms - s.at >= 2000) s.listed = true, List(e, board ? "board" : e == local_entity ? "you" : "body");
        if (board) Board(e, s);
        if (board || e == local_entity) Running(e, board ? "board" : "you", s);
        ++it;
    }
}

}  // namespace ds2coop::fxprobe
