#include "mod/animals.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include "mod/animal_rules.hpp"
#include "mod/edition.hpp"
#include "mod/game.hpp"
#include "mod/log.hpp"
#include "mod/selfcheck.hpp"
#include "mod/session.hpp"
#include "mod/visit.hpp"

namespace ds2coop::animals {
namespace {
using Time = unsigned long long;

constexpr const char* kNames[] = {"?", "Kangaroo", "Quokka", "Koala", "Mole", "Wombat", "TasmanianDevil", "Platypus", "Emu", "Bilby", "Lyrebird"};
const char* Name(std::uint8_t type) { return type < std::size(kNames) ? kNames[type] : "?"; }

template <class T>
T Rd(const void* p, std::size_t at) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + at, &v, sizeof(v));
    return v;
}
double Dist(const double a[3], const double b[3]) { return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]); }

struct Living : Animal {
    void* entity = nullptr;
    char* component = nullptr;
    std::uint32_t flags = 0;
    bool kept = false;  // the game keeps its state under its number: not so for one a structure made
};
struct Piece {  // an animal as cargo here
    std::uint8_t type = 0;
    std::int32_t colour = 0;
    std::uint64_t link = 0;
    Time first = 0;  // 0: there from the start
    bool counted = false;
};
struct Catch {
    Animal a;
    Time at = 0;
};
struct Taken {  // another player's catch, still to be done here
    Animal a;
    int player = 0;
    Time at = 0, removed = 0;
    bool waited = false, no_such = false;
};

std::vector<Living> g_living;
std::map<std::uint32_t, std::uint32_t> g_kept;   // number -> the flags the game keeps
std::map<std::uint32_t, Animal> g_met;           // every animal that lived here since the load
std::map<std::uint64_t, Piece> g_pieces;         // by record id
std::map<std::uint32_t, Time> g_mine, g_theirs;  // caught by you, removed for another
std::vector<Catch> g_catches;
std::vector<Taken> g_taken;
std::map<std::uint32_t, int> g_told;
Compare g_compare;
bool g_started = false;
double g_me[3] = {};

void Reset() {
    g_living.clear(), g_kept.clear(), g_met.clear(), g_pieces.clear(), g_mine.clear(), g_theirs.clear();
    g_catches.clear(), g_taken.clear(), g_told.clear();
    g_compare = {}, g_started = false;
}

// A guest speaks of the animals of the host's world only.
bool Shared() { return session::Active() && session::PartnerConnected() && (session::MyPlayer() == 0 || (session::MyPlayer() > 0 && visit::Here())); }

// DSAnimalManager: +0x10 count, +0x18 DSAnimalInfo[count] of 0xE8 (+0x08 entity id or -1, +0x88 entity).
void ReadLiving(const void* mgr) {
    g_living.clear();
    const auto n = Rd<std::int32_t>(mgr, 0x10);
    const char* infos = Rd<const char*>(mgr, 0x18);
    for (std::int32_t i = 0; infos && i < n && i < 0x8000; ++i) {
        const char* info = infos + std::size_t(i) * 0xE8;
        if (Rd<std::uint64_t>(info, 8) == ~0ull) continue;
        Living l;
        l.entity = Rd<void*>(info, 0x88);
        game::WorldTransform t{};
        if (!game::IsKindOf(l.entity, ".?AVEntity@@") || !game::GetWorldTransform(l.entity, &t)) continue;
        l.component = static_cast<char*>(game::FindComponent(l.entity, "DSAnimalComponent"));
        if (!l.component) continue;
        l.id = Rd<std::uint32_t>(l.component, 0x50), l.kept = Rd<std::uint8_t>(l.component, 0x354) != 0 && l.id;
        l.flags = Rd<std::uint32_t>(l.component, 0x1A0), l.colour = Rd<std::int32_t>(l.component, 0x1A4);
        l.type = Rd<std::uint8_t>(info, 0xA4);
        std::copy_n(t.pos, 3, l.pos);
        g_living.push_back(l);
        if (l.kept) g_met[l.id] = l;
    }
}

// The states the game keeps (and saves): +0x20 a table of {number, index, number | 1 << 31} with +0x2C places, +0x40 records of 0x58,
// flags at +8, +0x38 how many.
std::map<std::uint32_t, std::uint32_t> ReadKept(const void* mgr) {
    std::map<std::uint32_t, std::uint32_t> kept;
    const auto places = Rd<std::int32_t>(mgr, 0x2C), n = Rd<std::int32_t>(mgr, 0x38);
    const char* table = Rd<const char*>(mgr, 0x20);
    const char* records = Rd<const char*>(mgr, 0x40);
    if (!table || !records || places <= 0 || places > 0x10000 || n <= 0 || n > 0x10000) return kept;
    struct Place { std::uint32_t id; std::int32_t index; std::uint32_t mark; };
    std::vector<Place> all(static_cast<std::size_t>(places));
    std::vector<char> recs(static_cast<std::size_t>(n) * 0x58);
    if (!game::ReadMemory(table, all.data(), all.size() * sizeof(Place)) || !game::ReadMemory(records, recs.data(), recs.size())) return kept;
    for (const Place& p : all)
        if (p.mark && p.mark == (p.id | 0x80000000u) && p.index >= 0 && p.index < n)
            std::memcpy(&kept[p.id], recs.data() + std::size_t(p.index) * 0x58 + 8, 4);
    return kept;
}

// Every record of an animal as cargo: DSBaggageManager +0x80 count, +0x88 the records (docs/re/floor-cargo.md).
void ReadPieces(Time now) {
    void* mgr = nullptr;
    game::ReadMemory(game::Get().baggage_manager, &mgr, 8);
    const auto n = Rd<std::int32_t>(mgr, 0x80);
    void* const* list = Rd<void* const*>(mgr, 0x88);
    std::map<std::uint64_t, Piece> found;
    for (std::int32_t i = 0; list && i < n && i < 0x8000; ++i) {
        void* b = Rd<void*>(list, std::size_t(i) * 8);
        void* item = Rd<void*>(b, 0x38);
        const auto type = Rd<std::uint8_t>(item, 0x7C);
        const auto state = Rd<std::uint8_t>(b, 0x83);
        if (!type || type >= std::size(kNames) || state == 0 || state == 3) continue;
        const auto id = Rd<std::uint64_t>(b, 0x18);
        const auto was = g_pieces.find(id);
        Piece p = was != g_pieces.end() ? was->second : Piece{type, Rd<std::int32_t>(item, 0x80), Rd<std::uint64_t>(b, 0x28), g_started ? now : 0};
        if (was == g_pieces.end())
            LOG("[animal] cargo %llX is a %s, colour %d: name %08X, order link %016llX, state %u, flags %08X %08X, slot %p%s", static_cast<unsigned long long>(id), Name(type),
                p.colour, Rd<std::uint32_t>(item, 0x44), static_cast<unsigned long long>(p.link), state, Rd<std::uint32_t>(b, 0xE8), Rd<std::uint32_t>(b, 0xEC),
                Rd<void*>(b, 0x98), g_started ? "" : " (here from the start)");
        found.emplace(id, p);
    }
    for (const auto& [id, p] : g_pieces)
        if (!found.contains(id)) LOG("[animal] cargo %llX (%s) is gone from this world", static_cast<unsigned long long>(id), Name(p.type));
    g_pieces.swap(found);
}

// The game has made an animal into cargo: its kept state says so, whoever drew it. Told once the piece it became is found.
void Caught(Time now) {
    for (auto it = g_catches.begin(); it != g_catches.end();) {
        Piece* made = nullptr;
        for (auto& [id, p] : g_pieces)
            if (p.first && !p.counted && p.link && p.type == it->a.type && p.first + 20000 >= it->at) made = &p;
        if (!made && now - it->at < 5000) {
            ++it;
            continue;
        }
        const Cargo cargo = made ? CargoOf(made->link) : Cargo::unknown;
        if (made) made->counted = true;
        LOG("[animal] you caught %s %08X at %.1f %.1f %.1f: %s", Name(it->a.type), it->a.id, it->a.pos[0], it->a.pos[1], it->a.pos[2],
            cargo == Cargo::ordinary ? "one piece of ordinary cargo" : cargo == Cargo::order ? "cargo of an order: the others keep theirs" : "no new piece of cargo found: the others keep theirs");
        if (Shared()) session::QueueEvent(ToEvent(it->a, Step::caught, cargo));
        it = g_catches.erase(it);
    }
}

void DoTaken(Time now) {
    for (auto it = g_taken.begin(); it != g_taken.end();) {
        Taken& t = *it;
        const auto alive = std::find_if(g_living.begin(), g_living.end(), [&](const Living& l) { return l.kept && l.id == t.a.id; });
        const auto kept = g_kept.find(t.a.id);
        const bool marked = kept != g_kept.end() && (kept->second & kCaught);
        if (g_mine.contains(t.a.id)) {
            selfcheck::Auto("animal-gone", false, "%s %08X was caught twice: by you and by player %d", Name(t.a.type), t.a.id, t.player + 1);
            it = g_taken.erase(it);
            continue;
        }
        if (t.removed) {
            if (now - t.removed < 3000) {
                ++it;
                continue;
            }
            const bool gone = alive == g_living.end() && marked;
            selfcheck::Auto("animal-gone", gone, "%s %08X, caught by player %d: %s, the game keeps it as %s", Name(t.a.type), t.a.id, t.player + 1,
                            alive == g_living.end() ? "no longer in this world" : "still in this world", marked ? "caught" : "not caught");
            if (gone && Dist(g_me, t.a.pos) < 30)
                selfcheck::Ask("animal-seen", "Player %d caught an animal near you. Did it go from the ground here, so there is only the one they have?", t.player + 1);
            it = g_taken.erase(it);
            continue;
        }
        if (alive == g_living.end()) {
            if (marked) {  // the copied world had it so already
                LOG("[animal] %s %08X, caught by player %d: already gone here", Name(t.a.type), t.a.id, t.player + 1);
                it = g_taken.erase(it);
                continue;
            }
            if (!t.no_such && now - t.at > 3000 && Dist(g_me, t.a.pos) < 40) {
                t.no_such = true;
                selfcheck::Auto("animal-gone", false, "player %d caught %s %08X %.0f m from you, and no animal with that number lives here", t.player + 1, Name(t.a.type), t.a.id,
                                Dist(g_me, t.a.pos));
            }
            it = now - t.at > 1800000 ? g_taken.erase(it) : it + 1;  // the game brings animals back in time: not taken for ever
            continue;
        }
        const Do what = Decide(t.a, Cargo::ordinary, alive->type, alive->flags);
        if (what == Do::leave) {
            LOG("[animal] %08X, caught by player %d as a %s, is a %s here, flags %X: left alone", t.a.id, t.player + 1, Name(t.a.type), Name(alive->type), alive->flags);
            it = g_taken.erase(it);
            continue;
        }
        if (what == Do::wait) {
            if (!t.waited) LOG("[animal] %s %08X, caught by player %d, is in your own hands: waiting", Name(t.a.type), t.a.id, t.player + 1);
            t.waited = true, ++it;
            continue;
        }
        // As the game does it with a caught one (0x1A707DF) and with one that was caught before the save (0x1A719AB): the mark, then away.
        // The game writes the mark into what it keeps when the entity goes.
        const std::uint32_t flags = Rd<std::uint32_t>(alive->component, 0x1A0) | kCaught;
        const bool ok = game::WriteMemory(alive->component + 0x1A0, &flags, 4) && game::RemoveEntity(alive->entity, false);
        LOG("[animal] %s %08X, caught by player %d, goes from this world (%.1f m from where they caught it, colour %d, theirs %d)%s", Name(t.a.type), t.a.id, t.player + 1,
            Dist(alive->pos, t.a.pos), alive->colour, t.a.colour, ok ? "" : ": the call failed");
        g_theirs[t.a.id] = now, t.removed = now;
        ++it;
    }
}

// Test tools: the animals near you in the log, and a few told to the others, who look for the same number.
void Probe(Time now) {
    static Time s_next = 0;
    static int s_lines = 0;
    if (now < s_next) return;
    s_next = now + 10000;
    std::string line;
    int near_you = 0, told = 0;
    for (const Living& l : g_living) {
        if (Dist(g_me, l.pos) > 60) continue;
        ++near_you;
        if (near_you <= 10) {
            char b[120];
            std::snprintf(b, sizeof(b), "; %s %08X%s colour %d flags %X at %.1f %.1f %.1f", Name(l.type), l.id, l.kept ? "" : " (not kept)", l.colour, l.flags, l.pos[0], l.pos[1], l.pos[2]);
            line += b;
        }
        if (l.kept && !(l.flags & (kDead | kCaught)) && Shared() && told < 5 && g_told[l.id] < 3) session::QueueEvent(ToEvent(l, Step::seen, Cargo::ordinary), 2), ++g_told[l.id], ++told;
    }
    if (near_you && s_lines++ < 400) LOG("[animal] %d within 60 m, %zu living, %zu kept%s", near_you, g_living.size(), g_kept.size(), line.c_str());
}

}  // namespace

void Tick(void* player, bool loading, Time now) {
    static Time s_next = 0;
    if (!player || loading) {
        if (g_started || !g_living.empty()) Reset();
        return;
    }
    if (now < s_next || !game::Get().animal_manager_global) return;
    s_next = now + 250;
    void* mgr = nullptr;
    game::WorldTransform me{};
    if (!game::ReadMemory(game::Get().animal_manager_global, &mgr, 8) || !mgr || !game::GetWorldTransform(player, &me)) return;
    std::copy_n(me.pos, 3, g_me);
    ReadLiving(mgr);
    static int s_quarter = 0;
    if (g_started && ++s_quarter % 4) return DoTaken(now);  // the tables: once a second
    auto kept = ReadKept(mgr);
    if (g_started)
        for (const auto& [id, flags] : kept) {
            if (!(flags & kCaught)) {  // it lives, or is back after days: it can be caught again
                if (const auto t = g_theirs.find(id); t != g_theirs.end() && now - t->second > 10000) g_theirs.erase(t);
                g_mine.erase(id);
                continue;
            }
            const auto was = g_kept.find(id);
            const auto met = g_met.find(id);
            if ((was != g_kept.end() && (was->second & kCaught)) || g_theirs.contains(id) || met == g_met.end()) continue;
            g_mine[id] = now;
            g_catches.push_back({met->second, now});
        }
    g_kept.swap(kept);
    ReadPieces(now);
    g_started = true;
    Caught(now);
    DoTaken(now);
    if constexpr (kDevTools) Probe(now);
}

void Apply(int player, const net::WorldEvent& e, Time now) {
    Animal a;
    Step step;
    Cargo cargo;
    if (!g_started || !Shared() || !FromEvent(e, &a, &step, &cargo)) return;
    if (step == Step::caught) {
        LOG("[animal] player %d caught %s %08X at %.1f %.1f %.1f%s", player + 1, Name(a.type), a.id, a.pos[0], a.pos[1], a.pos[2],
            cargo == Cargo::ordinary ? "" : cargo == Cargo::order ? ": an order's, yours stays" : ": what it became is not known, yours stays");
        if (cargo == Cargo::ordinary && g_taken.size() < 64) g_taken.push_back({a, player, now});
        return;
    }
    if constexpr (kDevTools) {
        const auto l = std::find_if(g_living.begin(), g_living.end(), [&](const Living& v) { return v.kept && v.id == a.id; });
        const bool here = l != g_living.end();
        const auto kept = g_kept.find(a.id);
        // Too far to be loaded here, or gone here for a reason the game knows: says nothing.
        if (!here && (Dist(g_me, a.pos) > 40 || (kept != g_kept.end() && (kept->second & (kDead | kCaught))))) return;
        g_compare.Note(a.id, here && l->type == a.type);
        if (here) LOG("[animal] player %d's %s %08X colour %d is here too: %s, colour %d, %.1f m apart", player + 1, Name(a.type), a.id, a.colour, Name(l->type), l->colour, Dist(l->pos, a.pos));
        else LOG("[animal] player %d's %s %08X, %.0f m from you, does not live here", player + 1, Name(a.type), a.id, Dist(g_me, a.pos));
        if (const auto same = g_compare.Same())
            selfcheck::Auto("animals-match", *same, "%zu of player %d's animals live here under the same number, %zu do not", g_compare.same(), player + 1, g_compare.other());
    }
}

}  // namespace ds2coop::animals
