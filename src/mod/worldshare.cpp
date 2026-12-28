// Includes code from Stranded Together 2 by TrollTaylor, https://github.com/TrollTaylor/stranded-together-2
// Copyright (C) 2026 TrollTaylor and contributors, GPL-3.0: the game's lists and calls here are after Stranded Together 2 v0.4.0,
// native/mod/features/campaign_corpus.hpp and world_structures.cpp, see THIRD-PARTY-NOTICES.txt. Changed for this mod: its own messages.
#include "mod/worldshare.hpp"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <set>
#include <utility>

#include "mod/game.hpp"
#include "mod/log.hpp"
#include "mod/session.hpp"
#include "mod/worldshare_logic.hpp"
#include "mod/worldsync.hpp"

namespace ds2coop::worldshare {
namespace {

constexpr std::uint8_t kFound = 1, kRepaired = 2;  // a WorldEvent's flag; state: the entry's number, or the section's key and by how much
constexpr std::uint64_t kRail = 1ull << 50;        // else a road: area << 32 | hash
constexpr unsigned long long kAnswerMs = 12000;    // the ask goes out at once, the host's table each 5 s

template <class T>
T Rd(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}
char* Manager(void* global) { return Rd<char*>(global, 0); }

// ---- The corpus: manager +0x1918, 0x18 each: +8 its data (+0x58 its number, the same in every game), +0x10 flags, 4 open; count +0x6418.
std::map<std::uint32_t, char*> Entries() {
    std::map<std::uint32_t, char*> out;
    char* m = Manager(game::Get().corpus_global);
    const auto n = Rd<std::uint8_t>(m, 0x31A92) ? Rd<std::int32_t>(m, 0x6418) : 0;
    for (std::int32_t i = 0; i < n && i < 800; ++i) {
        char* e = m + 0x1918 + std::size_t(i) * 0x18;
        if (const auto* data = Rd<const char*>(e, 8)) out[Rd<std::uint32_t>(data, 0x58)] = e;
    }
    return out;
}
bool IsOpen(const char* e) { return Rd<std::uint16_t>(e, 0x10) & 4; }

bool Open(std::uint32_t number, char* e) {
    using Fn = void(__fastcall*)(char* manager, char* entry, std::uint64_t, std::uint16_t flags);
    bool ok = false;
    if (void* fn = game::Get().corpus_unlock) {
        __try {
            reinterpret_cast<Fn>(fn)(Manager(game::Get().corpus_global), e, 0, 0);
            ok = true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    LOG("[corpus] entry %u of another player's: %s", number, !ok ? "the game call FAILED" : IsOpen(e) ? "opened" : "not opened (the game has a newer one)");
    return ok;
}

// ---- Roads: manager +0x28 its lock, +0xC0 the sections' count, +0xC8 them, 0x1C each: +4 area, +8 hash, +0xC condition, +0x15 complete; +0xE2 look
// again. Monorails: manager +0x18 the lines' count, +0x20 them, 0x3B8 each: +0x320 count and +0x328 parts, 0x40 each: +8 condition, +0x38 number.
std::map<std::uint64_t, float> Conditions() {
    std::map<std::uint64_t, float> out;
    if (char* m = Manager(game::Get().roads_global)) {
        auto* lock = reinterpret_cast<SRWLOCK*>(m + 0x28);
        if (!TryAcquireSRWLockShared(lock)) return {};
        const auto n = Rd<std::int32_t>(m, 0xC0);
        const char* p = Rd<const char*>(m, 0xC8);
        for (std::int32_t i = 0; p && i < n && i < 4096; ++i, p += 0x1C)
            if (Rd<std::uint8_t>(p, 0x15)) out[std::uint64_t(Rd<std::uint32_t>(p, 4) & 0xFFFF) << 32 | Rd<std::uint32_t>(p, 8)] = Rd<float>(p, 0xC);
        ReleaseSRWLockShared(lock);
    }
    if (char* m = Manager(game::Get().rails_global)) {
        const auto lines = Rd<std::int32_t>(m, 0x18);
        const char* line = Rd<const char*>(m, 0x20);
        for (std::int32_t i = 0; line && i < lines && i < 256; ++i, line += 0x3B8) {
            const auto n = Rd<std::int32_t>(line, 0x320);
            const char* p = Rd<const char*>(line, 0x328);
            for (std::int32_t k = 0; p && k < n && k < 256; ++k, p += 0x40)
                if (const auto id = Rd<std::uint32_t>(p, 0x38); id != ~0u) out[kRail | id] = Rd<float>(p, 8);  // ~0: it does not wear
        }
    }
    std::erase_if(out, [](const auto& x) { return !(x.second >= 0 && x.second <= 100); });
    return out;
}

bool SetRail(std::uint32_t id, float by) {
    using Fn = void(__fastcall*)(void*, std::uint32_t id, float by);
    __try {
        reinterpret_cast<Fn>(game::Get().rail_add_condition)(nullptr, id, by / 100);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool SetCondition(std::uint64_t key, float from, float to) {
    if (key & kRail) return game::Get().rail_add_condition && SetRail(static_cast<std::uint32_t>(key), to - from);
    char* m = Manager(game::Get().roads_global);
    auto* lock = m ? reinterpret_cast<SRWLOCK*>(m + 0x28) : nullptr;
    if (!lock || !TryAcquireSRWLockExclusive(lock)) return false;
    bool done = false;
    const auto n = Rd<std::int32_t>(m, 0xC0);
    char* p = Rd<char*>(m, 0xC8);
    for (std::int32_t i = 0; p && i < n && i < 4096 && !done; ++i, p += 0x1C) {
        if ((std::uint64_t(Rd<std::uint32_t>(p, 4) & 0xFFFF) << 32 | Rd<std::uint32_t>(p, 8)) != key || !Rd<std::uint8_t>(p, 0x15)) continue;
        const std::uint8_t look = 1;
        done = game::WriteMemory(p + 0xC, &to, 4) && game::WriteMemory(m + 0xE2, &look, 1);
    }
    ReleaseSRWLockExclusive(lock);
    return done;
}

// Guest, of the world that stands here.
struct Section {
    float last = 0;
    unsigned long long told = 0;
};
std::map<std::uint64_t, Section> g_sections;
std::map<std::uint64_t, float> g_host;             // the host's conditions, those it told
std::set<std::uint32_t> g_tried;                   // corpus entries opened for others: one the game turns down is not tried again
std::map<std::uint32_t, unsigned long long> g_asked;
bool g_corpus_seen = false;

net::WorldEvent Event(std::uint8_t flag) {
    net::WorldEvent e;
    e.kind = net::EventKind::world, e.flag = flag;
    return e;
}

}  // namespace

std::vector<net::TableRow> Corpus() {
    std::map<std::uint64_t, std::uint32_t> bits;  // 32 entries a row: its key is number / 32 + 1
    for (const auto& [number, e] : Entries())
        if (IsOpen(e)) bits[number / 32 + 1] |= 1u << number % 32;
    std::vector<net::TableRow> out;
    for (const auto& [key, b] : bits) out.push_back({key, static_cast<std::int32_t>(b), 0});
    return out;
}

// Those that were worn once: there are many, and the others are as they were copied.
std::vector<net::TableRow> Tracks() {
    static std::set<std::uint64_t> s_worn;
    static std::uint32_t s_world = 0;
    if (const auto world = session::World(); std::exchange(s_world, world) != world) s_worn.clear();
    std::vector<net::TableRow> out;
    for (const auto& [key, condition] : Conditions()) {
        if (condition < 100) s_worn.insert(key);
        if (s_worn.count(key)) out.push_back({key, static_cast<std::int32_t>(std::lround(condition * 100)), 0});
    }
    return out;
}

void Take(const net::WholeTable& host, unsigned long long now) {
    if (host.kind == net::Table::tracks) {
        g_host.clear();
        for (const net::TableRow& r : host.rows) g_host[r.key] = r.value / 100.0f;
        return;
    }
    std::set<std::uint32_t> theirs;
    for (const net::TableRow& r : host.rows)
        for (std::uint32_t b = 0; b < 32; ++b)
            if (static_cast<std::uint32_t>(r.value) >> b & 1) theirs.insert(static_cast<std::uint32_t>(r.key - 1) * 32 + b);
    const auto all = Entries();
    int open = 0, ask = 0;
    for (const auto& [number, e] : all) {
        const bool here = IsOpen(e), there = theirs.count(number) != 0;
        if (there && !here && open < 3 && g_tried.insert(number).second) Open(number, e), ++open;  // a few at a time: each has a notice
        if (!here || there || ask >= 8) continue;
        auto& at = g_asked[number];
        if (at && now - at < 30000) continue;
        at = now, ++ask;
        net::WorldEvent ev = Event(kFound);
        std::memcpy(ev.state.data(), &number, 4);
        worldsync::Ask(net::AskOp::change, {ev});
        LOG("[corpus] you found entry %u: the host is told", number);
    }
    if (!std::exchange(g_corpus_seen, true)) LOG("[corpus] the host has %zu entries open, of %zu here", theirs.size(), all.size());
}

void Tick(bool here, bool settled, unsigned long long now) {
    static unsigned long long s_next = 0;
    if (!here) {
        g_sections.clear(), g_host.clear(), g_tried.clear(), g_asked.clear(), g_corpus_seen = false;
        return;
    }
    if (!settled || now < s_next) return;
    s_next = now + 1000;
    for (const auto& [key, condition] : Conditions()) {
        Section& s = g_sections.try_emplace(key, Section{condition}).first->second;
        const auto host = g_host.find(key);
        switch (GuestTrack(condition, s.last, host != g_host.end() ? host->second : condition, s.told && now - s.told < kAnswerMs)) {
            case Track::tell: {
                const float by = condition - s.last;
                net::WorldEvent e = Event(kRepaired);
                std::memcpy(e.state.data(), &key, 8), std::memcpy(e.state.data() + 8, &by, 4);
                worldsync::Ask(net::AskOp::change, {e});
                s.last = condition, s.told = now;
                LOG("[wear] you repaired %s %llX by %.1f, now %.1f: the host is told", key & kRail ? "rail" : "road", static_cast<unsigned long long>(key), by, condition);
                break;
            }
            case Track::set:
                if (!SetCondition(key, condition, host->second)) break;
                s.last = host->second;
                LOG("[wear] %s %llX: %.1f here, %.1f at the host's: set", key & kRail ? "rail" : "road", static_cast<unsigned long long>(key), condition, s.last);
                break;
            case Track::nothing: s.last = std::min(s.last, condition);
        }
    }
}

void Asked(int player, const net::WorldEvent& e) {
    if (session::MyPlayer() != 0) return;
    if (e.flag == kFound) {
        std::uint32_t number = 0;
        std::memcpy(&number, e.state.data(), 4);
        const auto all = Entries();
        const auto it = all.find(number);
        LOG("[corpus] player %d found entry %u%s", player, number, it == all.end() ? ", not known here" : IsOpen(it->second) ? ", open here already" : "");
        if (it != all.end() && !IsOpen(it->second)) Open(number, it->second);
    } else if (e.flag == kRepaired) {
        std::uint64_t key = 0;
        float by = 0;
        std::memcpy(&key, e.state.data(), 8), std::memcpy(&by, e.state.data() + 8, 4);
        const auto all = Conditions();
        const auto it = all.find(key);
        if (!(by > 0 && by <= 100) || it == all.end()) return LOG("[wear] player %d repaired %llX: not known here", player, static_cast<unsigned long long>(key));
        const float to = std::min(it->second + by, 100.0f);
        const bool ok = SetCondition(key, it->second, to);
        LOG("[wear] player %d repaired %s %llX by %.1f: %.1f -> %.1f%s", player, key & kRail ? "rail" : "road", static_cast<unsigned long long>(key), by, it->second, to,
            ok ? "" : ", FAILED");
    }
}

}  // namespace ds2coop::worldshare
