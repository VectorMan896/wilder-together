#include "mod/stationprobe.hpp"
#include "mod/facility_stock.hpp"
#include "mod/session.hpp"

#include <windows.h>

#include <nmmintrin.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "mod/game.hpp"
#include "mod/log.hpp"

namespace ds2coop::stationprobe {
namespace {

template <class T>
T Rd(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}

template <class... A>
std::string Text(const char* format, A... a) {
    char out[256];
    std::snprintf(out, sizeof(out), format, a...);
    return out;
}

// The id the game gives a structure's cargo node (0x12711D1): crc32c of "construction_%x" from 0, top bit cleared.
std::uint32_t NodeId(std::uint32_t construction) {
    std::uint32_t h = 0;
    for (char c : Text("construction_%x", construction)) h = _mm_crc32_u8(h, static_cast<unsigned char>(c));
    return h & 0x7FFFFFFF;
}

// Slot: +0 type, +0x10 count and +0x18 list of its stacks, each with +0x108 pieces (the walk 0x1188220 does).
std::string Slots(const void* node) {
    std::string out;
    const auto n = std::clamp(Rd<std::int32_t>(node, 0x28), 0, 32);
    const auto* slots = Rd<const char*>(node, 0x30);
    for (std::int32_t i = 0; slots && i < n; ++i) {
        const char* slot = slots + i * 0x1D0;
        const auto stacks = std::clamp(Rd<std::int32_t>(slot, 0x10), 0, 1024);
        const auto* list = Rd<const char*>(slot, 0x18);
        int pieces = 0;
        for (std::int32_t k = 0; list && k < stacks; ++k) pieces += Rd<std::int32_t>(Rd<void*>(list, k * 8), 0x108);
        out += Text(" %02X:%d", Rd<std::uint8_t>(slot, 0), pieces);
    }
    return out;
}

// A structure's own materials (the box at +0x200): yours +0x48, the others' as the game adds them up (0x134A350).
std::string Box(const void* point) {
    const void* box = Rd<void*>(point, 0x200);
    if (!box) return " none";
    std::string out;
    const auto n = std::clamp(Rd<std::int32_t>(box, 8), 0, 256);
    const auto* others = Rd<const char*>(box, 0x10);
    for (std::size_t i = 0; i < 6; ++i) {
        int rest = Rd<std::int32_t>(box, 0x28 + i * 4);
        for (std::int32_t k = 0; others && k < n; ++k) rest += Rd<std::int32_t>(others, k * 0x38 + 0x10 + i * 4);
        out += Text(" %d+%d", Rd<std::int32_t>(box, 0x48 + i * 4), rest);
    }
    return out;
}

std::map<std::string, std::string> g_seen;
int g_lines = 0;

void Note(const std::string& what, const std::string& now) {
    std::string& was = g_seen[what];
    if (was == now) return;
    if (g_lines < 600) ++g_lines, LOG("[station] %s: %s%s", what.c_str(), was.empty() ? "" : "now ", now.c_str());
    was = now;
}

// The road manager's record of a road (docs/re/world-features.md #45): 0x1C bytes, id +8, left +0xC, building +0x14, complete +0x15.
std::string Road(std::uint32_t road) {
    const auto* fn = static_cast<const char*>(game::Get().road_is_complete);
    const void* mgr = fn ? Rd<void*>(fn + 0x16 + Rd<std::int32_t>(fn, 0x12), 0) : nullptr;
    const auto n = std::clamp(Rd<std::int32_t>(mgr, 0xC0), 0, 4096);
    const auto* list = Rd<const char*>(mgr, 0xC8);
    for (std::int32_t i = 0; list && i < n; ++i)
        if (const char* r = list + i * 0x1C; Rd<std::uint32_t>(r, 8) == road)
            return Text(", road %X: building %u, complete %u, about %d left", road, Rd<std::uint8_t>(r, 0x14), Rd<std::uint8_t>(r, 0x15),
                        static_cast<int>(std::clamp(Rd<float>(r, 0xC), 0.f, 1000.f) / 25) * 25);  // it wears all the time
    return Text(", road %X: not in the road manager", road);
}

// What the map wants built (#45, #111): roads 13, mines 17 and 18, monorail 25, boring machines 26, and the mines' shelves 27.
std::string MapBuild(const void* c, std::uint8_t kind) {
    std::string now = Text("level %u, you", Rd<std::uint8_t>(c, 0x3F5));
    for (std::size_t m = 0; m < 6; ++m) now += Text(" %d", Rd<std::int32_t>(c, 0x280 + m * 4));
    const void* others = Rd<void*>(c, 0x1F8);
    const auto n = std::clamp(Rd<std::int32_t>(others, 8), 0, 256);
    const auto* list = Rd<const char*>(others, 0x10);
    now += ", others";
    for (std::size_t m = 0; m < 6; ++m) {
        int sum = Rd<std::int32_t>(others, 0x28 + m * 4);
        for (std::int32_t k = 0; list && k < n; ++k) sum += Rd<std::int32_t>(list, k * 0x38 + 0x10 + m * 4);
        now += Text(" %d", sum);
    }
    const void* state = nullptr;  // one of several: found by its class (the first one is another's, log 2026-12-26)
    for (std::int32_t i = 0, m = std::clamp(Rd<std::int32_t>(c, 0x1A0), 0, 16); i < m && !state; ++i) {
        const void* p = Rd<void*>(Rd<void*>(c, 0x1A8), i * 8);
        if (p && std::strstr(game::ClassName(p), "RebuilderState")) state = p;
    }
    if (state) now += Text(", rebuilt once %u, state %u", Rd<std::uint8_t>(state, 0x14) & 1, Rd<std::uint8_t>(state, 0x15));
    if (state && kind == 13) now += Road(Rd<std::uint32_t>(state, 0x60));
    if (kind == 17 || kind == 18 || kind == 27) {
        const void* node = Rd<void*>(c, 0x258);
        now += Text(", carrier %u node %08X slots", Rd<std::uint8_t>(node, 0x10), Rd<std::uint32_t>(node, 0x20)) + Slots(node);
    }
    return now;
}

char* Manager() {
    const auto* init = static_cast<const char*>(game::Get().construction_init);
    return init ? Rd<char*>(init + 0x16 + Rd<std::int32_t>(init, 0x12), 0) : nullptr;
}

void Structures() {
    char* mgr = Manager();
    if (!mgr) return;
    std::vector<std::pair<std::string, std::string>> found, built;
    auto* lock = reinterpret_cast<PSRWLOCK>(mgr + 0x60);
    if (!TryAcquireSRWLockShared(lock)) return;
    const auto n = std::clamp(Rd<std::int32_t>(mgr, 0xB8), 0, 4096);
    void* const* list = Rd<void* const*>(mgr, 0xC0);
    for (std::int32_t i = 0; list && i < n; ++i) {
        const void* c = Rd<void*>(list, i * 8);
        const auto kind = Rd<std::uint8_t>(c, 0x28);
        if (c && (kind == 13 || kind == 17 || kind == 18 || kind == 25 || kind == 26 || kind == 27)) {
            const char* what = kind == 13 ? "road" : kind == 25 ? "monorail" : kind == 26 ? "boring machine" : kind == 27 ? "mine shelf" : "mine";
            const std::string key = Text("%s id %X owner %u", what, Rd<std::uint32_t>(c, 0x70), Rd<std::uint8_t>(c, 0x30));
            if (!g_seen.count(key)) LOG("[mapbuild] %s is at %.1f %.1f", key.c_str(), Rd<double>(c, 0xF0), Rd<double>(c, 0xF8));
            auto report = MapBuild(c, kind);
            if (kind == 17 || kind == 18) report += ", mine box yours+others" + Box(c);
            built.emplace_back(key, std::move(report));
        }
        if (!c || kind > 3) continue;  // delivery base, shelter, safe house, postbox
        const auto id = Rd<std::uint32_t>(c, 0x70);
        const void* node = Rd<void*>(c, 0x258);
        std::string now = node ? Text("carrier %u, node %08X (%s), entity key %llX, slots", Rd<std::uint8_t>(node, 0x10),
                                      Rd<std::uint32_t>(node, 0x20), Rd<std::uint32_t>(node, 0x20) == NodeId(id) ? "from its id" : "NOT from its id",
                                      static_cast<unsigned long long>(Rd<std::uint64_t>(node, 0x18))) + Slots(node)
                               : std::string("no cargo node");
        now += Text("; level %u, you paid in", Rd<std::uint8_t>(c, 0x3F5));
        for (std::size_t m = 0; m < 6; ++m) now += Text(" %d", Rd<std::int32_t>(c, 0x280 + m * 4));
        now += ", in stock yours+others" + Box(c);
        found.emplace_back(Text("kind %u type %X id %X owner %u at %.1f %.1f", kind, Rd<std::uint32_t>(c, 0x2C), id,
                                Rd<std::uint8_t>(c, 0x30), Rd<double>(c, 0xF0), Rd<double>(c, 0xF8)), now);
    }
    ReleaseSRWLockShared(lock);
    for (const auto& [what, now] : found) Note(what, now);
    static int s_lines = 0;
    for (const auto& [what, now] : built) {
        std::string& was = g_seen[what];
        if (was == now) continue;
        if (s_lines < 1000) ++s_lines, LOG("[mapbuild] %s: %s%s", what.c_str(), was.empty() ? "" : "now ", now.c_str());
        was = now;
    }
}

// The system's two lists of 0x70-byte records: +0x28 the stations, +0x38 other structures. A record: six u64 amounts,
// +0x60 construction id, +0x66 station level, +0x68 type.
void Materials() {
    static std::map<std::uint32_t, stock::Reading> prior;
    static unsigned lines = 0;
    static std::uint32_t world = 0;
    const auto current = session::World();
    if (world != current) { prior.clear(); lines = 0; world = current; }
    const auto* global = static_cast<void* const*>(game::Get().raw_material_system);
    const void* system = global ? Rd<void*>(global, 0) : nullptr;
    for (std::size_t at : {std::size_t{0x28}, std::size_t{0x38}}) {
        const auto n = std::clamp(Rd<std::int32_t>(system, at), 0, 512);
        const auto* list = Rd<const char*>(system, at + 8);
        for (std::int32_t i = 0; list && i < n; ++i) {
            const char* r = list + i * 0x70;
            const auto id = Rd<std::uint32_t>(r, 0x60), type = Rd<std::uint32_t>(r, 0x68);
            if (stock::Box(type)) continue; // read the actual box in Structures()
            stock::Reading reading;
            if (!game::ReadMemory(r, reading.amounts.data(), sizeof(reading.amounts)) ||
                !game::ReadMemory(r + 0x30, reading.produced.data(), sizeof(reading.produced))) continue;
            reading.level = Rd<std::uint8_t>(r, 0x66);
            std::string now = Text("level %u, amounts", reading.level);
            for (const auto n64 : reading.amounts) now += Text(" %llu", static_cast<unsigned long long>(n64));
            Note(Text("materials of %s id %X type %X", at == 0x28 ? "station" : "structure", id, type), now);
            if (!world || at != 0x28 || type || !id || id == 0xffffffffu || lines >= 500) continue;
            const auto it = prior.find(id);
            const auto change = stock::Changed(it == prior.end() ? nullptr : &it->second, reading);
            if (change == stock::Change::unchanged) continue;
            constexpr const char* names[]{"initial", "same", "cycle", "level", "decrease", "increase", "mixed"};
            LOG("[stock] world %X station %X %s %s", world, id, names[static_cast<unsigned>(change)], now.c_str());
            ++lines;
            prior[id] = reading;
        }
    }
}

}  // namespace

void* CargoNodeNear(const double pos[3], double metres) {
    char* mgr = Manager();
    if (!mgr) return nullptr;
    auto* lock = reinterpret_cast<PSRWLOCK>(mgr + 0x60);
    if (!TryAcquireSRWLockShared(lock)) return nullptr;
    void* best = nullptr;
    const auto n = std::clamp(Rd<std::int32_t>(mgr, 0xB8), 0, 4096);
    void* const* list = Rd<void* const*>(mgr, 0xC0);
    for (std::int32_t i = 0; list && i < n; ++i) {
        const void* c = Rd<void*>(list, i * 8);
        void* const node = c && Rd<std::uint8_t>(c, 0x28) <= 3 ? Rd<void*>(c, 0x258) : nullptr;
        if (!node) continue;
        const double d = std::hypot(Rd<double>(c, 0xF0) - pos[0], Rd<double>(c, 0xF8) - pos[1], Rd<double>(c, 0x100) - pos[2]);
        if (d <= metres) best = node, metres = d;
    }
    ReleaseSRWLockShared(lock);
    return best;
}

void Tick(void* local_entity, unsigned long long now_ms) {
    static unsigned long long s_next = 0;
    if (!local_entity || now_ms < s_next) return;
    s_next = now_ms + 2000;
    Structures();
    Materials();
}

}  // namespace ds2coop::stationprobe
