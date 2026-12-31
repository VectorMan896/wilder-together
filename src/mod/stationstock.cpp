#include "mod/stationstock.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <ctime>
#include <cmath>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "mod/facility_stock.hpp"
#include "mod/feed.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/selfcheck.hpp"
#include "mod/session.hpp"
#include "mod/visit.hpp"
#include "mod/worldslot.hpp"

namespace ds2coop::stationstock {
namespace {

using stock::Amounts;

template <class T>
T Rd(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}

// The menus' picks: DSGameMenuCommandManager. +0x20 the end of the list of what was done and is not final yet (+0x28 the oldest; a pick's
// +8 the next, +0x10 the one before), +0x50 its lock, +0x68 requests waiting, +0x74 how many picks. Every Do, Undo and Fix runs under the lock.
constexpr std::size_t kEnd = 0x20, kOldest = 0x28, kLock = 0x50, kRequests = 0x68, kPicks = 0x74;
// A pick: +0x18 state (1 done, 2 undone, 3 final), +0x20 its six amounts. The two that change a station's record (0x70 bytes):
constexpr std::uint32_t kSupply = 0x427C6EDB, kConsume = 0x30A76004;  // what vtable +0 answers
// Several picks as one, DSGameMenuCommandSet: a recycled vehicle's materials are in one (made at 0x1763602; missed until 2026-12-31 11:30:14).
constexpr std::uint32_t kSet = 0x622559FE;
constexpr std::size_t kSetCount = 0x20, kSetParts = 0x28;
constexpr std::size_t kSupplyRecord = 0x50, kConsumeRecord = 0x80;    // the record, and right after it the whole copy Undo writes back
constexpr std::size_t kTimes = 0x30, kId = 0x60, kLevel = 0x66, kType = 0x68, kRecord = 0x70;

// What players built (record types stock::Box) keeps its materials in the structure (docs/re/stations-sync.md, "Post Boxes and safehouses players
// built"): component +0x200 a box, +0x48 six i32 of its own, the online players' +0x28 and a list (+8 count, +0x10; 0x38 each, amounts at
// +0x10). The total counts. +0x60: the six as they were before the last use picked, what an Undo writes back.
constexpr std::size_t kBox = 0x200, kOwn = 0x48, kOwnCopy = 0x60;
using Six = std::array<std::int32_t, 6>;
struct Box {
    std::uint32_t id = 0, kind = 0;
    std::array<float, 3> pos{};
    char* box = nullptr;
    Amounts most{};
};
Six Others(const char* box) {
    Six sum = Rd<Six>(box, 0x28);
    const char* list = Rd<char*>(box, 0x10);
    for (int k = 0, n = std::clamp(Rd<int>(box, 8), 0, 4096); list && k < n; ++k) {
        const Six one = Rd<Six>(list + k * 0x38, 0x10);
        for (int i = 0; i < 6; ++i) sum[i] += one[i];
    }
    return sum;
}
Amounts Total(const char* box, std::size_t at = kOwn) {
    const Six own = Rd<Six>(box, at), others = Others(box);
    Amounts out;
    for (int i = 0; i < 6; ++i) out[i] = static_cast<std::uint64_t>(std::max(0, own[i] + others[i]));
    return out;
}
// By as much as the total changed: its own number may be below 0, as when the game takes what others gave.
void Change(char* box, std::size_t at, const Amounts& from, const Amounts& to) {
    Six own = Rd<Six>(box, at);
    for (int i = 0; i < 6; ++i) own[i] += static_cast<std::int32_t>(to[i]) - static_cast<std::int32_t>(from[i]);
    game::WriteMemory(box + at, own.data(), sizeof(own));
}

// The boxes that stand in this world, or nothing when the game holds its list of structures now. For use at once: a structure can go.
std::optional<std::vector<Box>> Boxes() {
    const auto* init = static_cast<const char*>(game::Get().construction_init);
    char* mgr = init ? Rd<char*>(init + 0x16 + Rd<std::int32_t>(init, 0x12), 0) : nullptr;
    std::vector<Box> out;
    if (!mgr) return out;
    auto* lock = reinterpret_cast<SRWLOCK*>(mgr + 0x60);
    if (!TryAcquireSRWLockShared(lock)) return std::nullopt;
    const char* config = Rd<char*>(mgr, 0x28);
    void* const* list = Rd<void* const*>(mgr, 0xC0);
    for (int i = 0, n = std::clamp(Rd<int>(mgr, 0xB8), 0, 4096); list && i < n; ++i) {
        const char* c = Rd<char*>(list, i * 8);
        Box b;
        b.id = Rd<std::uint32_t>(c, 0x70), b.kind = Rd<std::uint8_t>(c, 0x28), b.box = Rd<char*>(c, kBox);
        if (!b.box || !net::StockStationOk(b.id) || !stock::Box(Rd<std::uint32_t>(c, 0x2C))) continue;
        const auto pos = Rd<std::array<double, 3>>(c, 0xF0);
        for (int k = 0; k < 3; ++k) b.pos[k] = static_cast<float>(pos[k]);
        // The most it holds at its level, as the game's own add (0x1356470) looks it up.
        const std::size_t sub = Rd<std::uint8_t>(c, 0x29);
        const char* of_kind = Rd<char*>(sub == 0xE ? Rd<char*>(config, 0x20 + b.kind * 8) : Rd<char*>(config, 0x138 + sub * 8), 0x30);
        if (!of_kind) continue;  // without its limit what a guest gives could not be counted
        const Six most = Rd<Six>(of_kind, 0x5DC + std::min<std::size_t>(Rd<std::uint8_t>(c, 0x3F5), 5) * 0x18);
        for (int k = 0; k < 6; ++k) b.most[k] = static_cast<std::uint64_t>(std::max(0, most[k]));
        out.push_back(b);
    }
    ReleaseSRWLockShared(lock);
    // An id two of them have names neither.
    std::vector<Box> once;
    for (const Box& b : out)
        if (std::count_if(out.begin(), out.end(), [&](const Box& o) { return o.id == b.id; }) == 1) once.push_back(b);
    return once;
}
const Box* BoxOf(const std::vector<Box>& boxes, std::uint32_t id) {
    const auto it = std::find_if(boxes.begin(), boxes.end(), [&](const Box& b) { return b.id == id; });
    return it == boxes.end() ? nullptr : &*it;
}
// Materials the story has not given yet: the game's add leaves them out (0xB5FE80).
std::array<bool, 6> Locked() {
    std::array<bool, 6> out{};
    const auto* global = static_cast<void* const*>(game::Get().raw_material_system);
    const void* system = global ? Rd<void*>(global, 0) : nullptr;
    const void* facts = Rd<void*>(system, 0x48);
    constexpr std::size_t fact[6]{0x38, 0, 0, 0x20, 0x28, 0x30};
    for (std::size_t i = 0; facts && i < 6; ++i) out[i] = fact[i] && Rd<void*>(facts, fact[i]) && !Rd<std::uint8_t>(system, 0x50 + i);
    return out;
}

struct Pick {
    bool supply = false;
    bool boxed = false;      // of a box: its amounts are not in the record
    std::uint32_t id = 0;    // the station's, or the box's in this game
    char* record = nullptr;
    char* copy = nullptr;
    Amounts amounts{};
};

char* Manager() {
    const auto* global = static_cast<char* const*>(game::Get().menu_commands);
    return global ? Rd<char*>(global, 0) : nullptr;
}

void AddPick(char* c, int depth, std::vector<Pick>& out) {
    if (!c || Rd<int>(c, 0x18) != 1) return;
    const auto id = reinterpret_cast<std::uint32_t (*)(void*)>(Rd<void*>(Rd<void*>(c, 0), 0));
    const std::uint32_t kind = id ? id(c) : 0;
    if (kind == kSet && depth < 4) {
        char* const* parts = Rd<char* const*>(c, kSetParts);
        for (int i = 0, n = std::clamp(Rd<int>(c, kSetCount), 0, 64); parts && i < n; ++i) AddPick(Rd<char*>(parts, i * 8), depth + 1, out);
        return;
    }
    if (kind != kSupply && kind != kConsume) return;
    Pick p;
    p.supply = kind == kSupply;
    const std::size_t at = p.supply ? kSupplyRecord : kConsumeRecord;
    p.record = Rd<char*>(c, at), p.copy = c + at + 8, p.amounts = Rd<Amounts>(c, 0x20);
    const auto type = Rd<std::uint32_t>(p.record, kType);
    p.id = Rd<std::uint32_t>(p.record, kId), p.boxed = stock::Box(type);
    if (p.record && (!type || p.boxed)) out.push_back(p);
}

// Under the manager's lock.
std::vector<Pick> Picks(char* mgr) {
    std::vector<Pick> out;
    int n = 0;
    for (char* c = Rd<char*>(mgr, kOldest); c && c != mgr + kEnd && n < 256; c = Rd<char*>(c, 8), ++n) AddPick(c, 0, out);
    return out;
}

struct Lock {
    SRWLOCK* lock;
    explicit Lock(char* mgr) : lock(reinterpret_cast<SRWLOCK*>(mgr + kLock)) {
        if (!TryAcquireSRWLockExclusive(lock)) lock = nullptr;
    }
    ~Lock() { if (lock) ReleaseSRWLockExclusive(lock); }
    explicit operator bool() const { return lock != nullptr; }
};

std::vector<char*> Records() {
    std::vector<char*> out;
    const auto* global = static_cast<void* const*>(game::Get().raw_material_system);
    const void* system = global ? Rd<void*>(global, 0) : nullptr;
    char* list = Rd<char*>(system, 0x30);
    for (int i = 0, n = std::clamp(Rd<int>(system, 0x28), 0, 512); list && i < n; ++i) {
        char* r = list + i * kRecord;
        if (net::StockStationOk(Rd<std::uint32_t>(r, kId)) && !Rd<std::uint32_t>(r, kType)) out.push_back(r);
    }
    return out;
}
char* Record(std::uint32_t station) {
    for (char* r : Records())
        if (Rd<std::uint32_t>(r, kId) == station) return r;
    return nullptr;
}

std::string Text(const auto& a) {
    std::string s;
    for (auto n : a) s += (s.empty() ? "" : " ") + std::to_string(n);
    return s;
}
net::StockAmounts Wire(const Amounts& a) {
    net::StockAmounts out;
    for (int i = 0; i < 6; ++i) out[i] = static_cast<std::uint32_t>(std::min<std::uint64_t>(a[i], net::kStockMost));
    return out;
}
Amounts Game(const net::StockAmounts& a) {
    Amounts out;
    std::copy(a.begin(), a.end(), out.begin());
    return out;
}
// What says that a record changed by itself: a production's times and the level.
struct Stamp {
    stock::Times times{};
    std::uint8_t level = 0;
    bool operator==(const Stamp&) const = default;
};
Stamp StampOf(const char* record) { return {Rd<stock::Times>(record, kTimes), Rd<std::uint8_t>(record, kLevel)}; }

// ---- A guest ----

std::mutex g_mutex;  // taken after the manager's lock, never before it
enum class Ask { none, asked, granted, refused };
Ask g_ask = Ask::none;
net::StockOrder g_order;
std::uint32_t g_here = 0;              // the order's station or box as this game knows it
bool g_unknown = false;                // refused here: the host has not told of that box
net::StockAnswer g_answer;
unsigned long long g_asked_ms = 0;     // sent last
std::uint32_t g_serial = 0;            // the newest order of this visit; 0: none
unsigned long long g_heard_ms = 0;     // the host told its stocks: it shares them
std::uint32_t g_seq = 0, g_box_seq = 0;
bool g_passed = false;                 // the host has done this confirm: the game may finish it
struct Told {
    Amounts was{}, told{};
    Stamp stamp;
    bool changed = false;
};
std::map<std::uint32_t, Told> g_told;  // station, or box by its id here: what was written here last
struct HostBox {
    net::StockBox at;
    unsigned long long ms = 0;
};
std::map<std::uint32_t, HostBox> g_host_boxes;  // by the host's id
bool SamePlace(const Box& here, const net::StockBox& there) {
    float d = 0;
    for (int i = 0; i < 3; ++i) d += (here.pos[i] - there.pos[i]) * (here.pos[i] - there.pos[i]);
    return here.kind == there.kind && d <= 0.7f * 0.7f;  // as posts.cpp pairs their lockers
}

bool Guest() { return session::MyPlayer() > 0 && session::PartnerConnected() && visit::Here(); }
void Forget() { g_ask = Ask::none, g_passed = false, g_serial = 0, g_seq = g_box_seq = 0, g_heard_ms = 0, g_unknown = false, g_told.clear(), g_host_boxes.clear(); }

// The stations' picks of this confirm as one order: g_ask says what came of it. False: this game's structures cannot be read now.
bool MakeOrder(char* mgr) {
    Amounts take{}, give{};
    std::uint32_t station = 0;
    bool boxed = false;
    std::optional<Amounts> before, after;  // of the whole menu; not known: all that was offered is asked for, and the host refuses if it does not fit
    for (const Pick& p : Picks(mgr)) {
        const std::uint32_t id = p.id;
        if (!net::StockStationOk(id)) continue;
        if (station && id != station) {  // a menu has one station; seen otherwise: only the first is shared
            selfcheck::Auto("stock-once", false, "one menu used the materials of two stations, %X and %X", station, id);
            continue;
        }
        if (!station && !p.boxed && StampOf(p.copy) == StampOf(p.record)) before = Rd<Amounts>(p.copy, 0), after = Rd<Amounts>(p.record, 0);
        station = id, boxed = p.boxed;
        for (int i = 0; i < 6; ++i) (p.supply ? give : take)[i] += p.amounts[i];
    }
    if (take == Amounts{} && give == Amounts{}) return true;
    g_here = station, g_unknown = false;
    // Better than a pick's own copy, for a later pick may have taken an earlier one in: what the host told before this menu.
    if (!boxed)
        if (const char* r = Record(station))
            if (const auto told = g_told.find(station); told != g_told.end() && told->second.stamp == StampOf(r)) before = told->second.told, after = Rd<Amounts>(r, 0);
    if (boxed) {
        const auto boxes = Boxes();
        if (!boxes) return false;
        const Box* here = BoxOf(*boxes, station);
        if (const auto told = g_told.find(station); here && told != g_told.end()) before = told->second.told, after = Total(here->box);
        station = 0;
        for (const auto& [id, b] : g_host_boxes)
            if (here && GetTickCount64() - b.ms < 5000 && SamePlace(*here, b.at)) station = id;
        if (!station) {
            LOG("[stock] box %X: the host's game does not have it now: the menu's picks are called off", g_here);
            g_ask = Ask::refused, g_unknown = true;
            return true;
        }
    }
    if (before && after) {
        const Amounts said_take = take, said_give = give;
        stock::Really(*before, *after, take, give);
        if (take != said_take || give != said_give) {
            std::string all;
            int n = 0;
            for (char* c = Rd<char*>(mgr, kOldest); c && c != mgr + kEnd && n < 12; c = Rd<char*>(c, 8), ++n) all += std::string(" ") + game::ClassName(c) + ":" + std::to_string(Rd<int>(c, 0x18));
            LOG("[stock] the picks say take %s, give %s; the record went %s -> %s. The picks:%s", Text(said_take).c_str(), Text(said_give).c_str(), Text(*before).c_str(), Text(*after).c_str(), all.c_str());
        }
    }
    if (take == Amounts{} && give == Amounts{}) return g_passed = true;  // full here: the game took it for nothing, as it does alone
    static std::uint32_t s_serial = 0;  // grows over restarts of the game too
    s_serial = std::max(s_serial + 1, static_cast<std::uint32_t>(std::time(nullptr)));
    g_order = {session::World(), s_serial, station, Wire(take), Wire(give)};
    g_serial = s_serial, g_ask = Ask::asked, g_asked_ms = 0;
    if (boxed) LOG("[stock] box %X here is %X at the host", g_here, station);
    LOG("[stock] station %X: asking the host for order %u: take %s, give %s", station, g_serial, Text(g_order.take).c_str(), Text(g_order.give).c_str());
    return true;
}

// The host did it: did the game here do the same?
void CompareOrder(char* mgr) {
    const auto told = g_told.extract(g_here);
    for (const Pick& p : Picks(mgr)) {
        if (p.id != g_here) continue;
        Amounts before = Rd<Amounts>(p.copy, 0), after = Rd<Amounts>(p.record, 0);
        if (p.boxed) {  // the copy its Undo has is of the last pick only: from what the host told before the menu
            const auto boxes = Boxes();
            const Box* b = boxes ? BoxOf(*boxes, g_here) : nullptr;
            if (!b || !told) return;
            before = told.mapped().told, after = Total(b->box);
        }
        if (!p.boxed && told && told.mapped().stamp == StampOf(p.record)) before = told.mapped().told;
        bool same = true;
        for (int i = 0; i < 6; ++i) same &= after[i] - before[i] == std::uint64_t(g_answer.after[i]) - g_answer.before[i];
        LOG("[stock] station %X: order %u, here %s -> %s, at the host %s -> %s", g_order.station, g_order.serial, Text(before).c_str(), Text(after).c_str(),
            Text(g_answer.before).c_str(), Text(g_answer.after).c_str());
        if (!p.boxed && !(StampOf(p.copy) == StampOf(p.record))) return;  // a production came in between
        const bool gave = g_order.give != net::StockAmounts{};
        selfcheck::Auto(p.boxed ? gave ? "built-give" : "built-once" : gave ? "stock-give" : "stock-once", same, "station %X went by %s in this game's menu and %s in the host's record", g_order.station,
                        same ? "the same" : "another amount", same ? "too" : "NOT the same");
        return;
    }
}

bool (*g_fix)(char*, void*) = nullptr;
// The menu's Confirm, under the manager's lock. False: not done yet, the game calls again (its own online picks wait the same way).
bool FixDetour(char* mgr, void* request) {
    Ask ask;
    {
        std::lock_guard<std::mutex> l(g_mutex);
        if (!Guest()) {
            Forget();
        } else if (g_ask == Ask::none && !g_passed && g_heard_ms && GetTickCount64() - g_heard_ms < 10000) {
            if (!MakeOrder(mgr)) return false;
        }
        ask = g_ask;
        if (ask == Ask::granted) CompareOrder(mgr), g_ask = Ask::none, g_passed = true;
    }
    if (ask == Ask::asked) return false;
    if (ask == Ask::refused) {
        if (!reinterpret_cast<bool (*)(char*, int)>(game::Get().menu_commands_undo)(mgr, 0)) return false;
        std::lock_guard<std::mutex> l(g_mutex);
        g_ask = Ask::none;
        if (std::exchange(g_unknown, false)) {
            feed::Post("Wilder Together: the host's game does not have this box right now, nothing was changed");
            return g_fix(mgr, request);
        }
        LOG("[stock] station %X: order %u was refused: the menu's picks are undone", g_order.station, g_order.serial);
        feed::Post("Wilder Together: somebody else changed this station's materials just now, nothing was done");
        selfcheck::Ask("stock-refused", "Somebody else changed the materials first, so your choice was called off. Is all as before it (nothing made, nothing you gave gone), and does the menu work?");
    }
    const bool done = g_fix(mgr, request);
    if (done) {
        std::lock_guard<std::mutex> l(g_mutex);
        g_passed = false;
    }
    return done;
}

// The host's amounts into this game's records. Under the manager's lock, with no pick open: no Undo can write an old copy back.
void Follow(const net::Stocks& s) {
    static int s_lines = 0;
    for (const net::Stock& x : s.list) {
        char* r = Record(x.station);
        if (!r) continue;
        const Amounts here = Rd<Amounts>(r, 0), told = Game(x.amounts);
        const Stamp stamp = StampOf(r);
        const auto it = g_told.find(x.station);
        if (it != g_told.end() && it->second.stamp == stamp) {
            const Told& t = it->second;
            if (t.changed && (here == t.told || here == t.was))
                selfcheck::Auto("stock-kept", here == t.told, "station %X: a second after the host's amounts were written it has %s", x.station,
                                here == t.told ? "them still" : "its OLD ones again");
            else if (here != t.told && s_lines < 300)
                ++s_lines, LOG("[stock] station %X changed here outside its menu: %s -> %s; the host has %s", x.station, Text(t.told).c_str(), Text(here).c_str(),
                               Text(told).c_str());
        }
        if (here != told) {
            if (s_lines < 300) ++s_lines, LOG("[stock] station %X: the host's %s instead of %s", x.station, Text(told).c_str(), Text(here).c_str());
            game::WriteMemory(r, told.data(), sizeof(told));
        }
        g_told[x.station] = {here, told, stamp, here != told};
    }
}

// The same for the boxes. False: the structures cannot be read now.
bool FollowBoxes(const net::StockBoxes& s) {
    static int s_lines = 0;
    const auto boxes = Boxes();
    if (!boxes) return false;
    for (const net::StockBox& x : s.list) {
        const auto b = std::find_if(boxes->begin(), boxes->end(), [&](const Box& o) { return SamePlace(o, x); });
        if (b == boxes->end()) continue;
        const Amounts here = Total(b->box), told = Game(x.amounts);
        const auto it = g_told.find(b->id);
        if (it != g_told.end() && it->second.changed && (here == it->second.told || here == it->second.was))
            selfcheck::Auto("built-kept", here == it->second.told, "box %X: a second after the host's amounts were written it has %s", b->id,
                            here == it->second.told ? "them still" : "its OLD ones again");
        if (here != told) {
            if (s_lines < 300) ++s_lines, LOG("[stock] box %X (the host's %X): %s instead of %s", b->id, x.id, Text(told).c_str(), Text(here).c_str());
            Change(b->box, kOwn, here, told);
        }
        g_told[b->id] = {here, told, {}, here != told};
    }
    return true;
}

// `mgr` null: loading, the records are left alone. A confirm that waits is answered all the same: the load may wait for it.
void GuestTick(session::StockMail& mail, char* mgr, unsigned long long now) {
    const std::uint32_t world = session::World();
    {
        std::lock_guard<std::mutex> l(g_mutex);
        for (const net::StockAnswer& a : mail.answers) {
            if (g_ask != Ask::asked || a.serial != g_order.serial || a.station != g_order.station || a.world != g_order.world) continue;
            g_answer = a, g_ask = a.granted ? Ask::granted : Ask::refused;
        }
        if (g_ask == Ask::asked && now - g_asked_ms >= 300) g_asked_ms = now, session::SendStock(0, net::EncodeStockOrder(g_order));
    }
    for (const net::Stocks& s : mail.stocks) {
        if (!mgr || s.world != world) continue;
        const Lock lock(mgr);
        std::lock_guard<std::mutex> l(g_mutex);
        g_heard_ms = now;
        if (s.seq <= g_seq || s.answered < g_serial) continue;  // older than what this game has asked since
        if (!lock || Rd<int>(mgr, kRequests) || Rd<int>(mgr, kPicks)) continue;  // a menu's picks are open: the next one, in a second
        g_seq = s.seq;
        Follow(s);
    }
    for (const net::StockBoxes& s : mail.boxes) {
        if (!mgr || s.world != world) continue;
        const Lock lock(mgr);
        std::lock_guard<std::mutex> l(g_mutex);
        for (const net::StockBox& b : s.list) g_host_boxes[b.id] = {b, now};
        if (s.seq <= g_box_seq || s.answered < g_serial) continue;
        if (!lock || Rd<int>(mgr, kRequests) || Rd<int>(mgr, kPicks)) continue;
        if (FollowBoxes(s)) g_box_seq = s.seq;
    }
}

// ---- The host ----

struct Seat {
    stock::Desk<net::StockAnswer> desk;
    std::uint32_t seq = 0;
};
std::array<Seat, session::kMaxPlayers> g_seats;
struct Undone {
    Amounts was{}, now{};
    stock::Times times{};
    bool boxed = false;
};
std::map<std::uint32_t, Undone> g_undone;  // stations changed for a guest while your own menu had picks open there: what its Undo must give

stock::Ledger g_ledger;
bool g_reloading = false;  // a load of the last save has begun, and the game does not show it yet
struct Redone {
    Amounts was{}, now{};
    unsigned long long ms = 0;
};
std::map<std::uint32_t, Redone> g_redone;

// Every frame, loading or not.
void Watch(bool ready) {
    static std::uint32_t s_world = 0, s_saves = 0, s_reloads = 0;
    const std::uint32_t world = session::MyPlayer() == 0 ? session::World() : 0;
    if (std::exchange(s_world, world) != world) g_ledger.Forget(), g_undone.clear(), g_redone.clear();
    if (const auto n = worldslot::Saves(); std::exchange(s_saves, n) != n) g_ledger.Saved();
    if (const auto n = worldslot::Reloads(); std::exchange(s_reloads, n) != n) g_ledger.Loaded(), g_undone.clear(), g_redone.clear(), g_reloading = true;
    if (!ready) g_reloading = false;
}

// Your last save was loaded again: what guests gave and took since goes in again.
void Redo(const std::vector<Box>& boxes, unsigned long long now) {
    std::erase_if(g_redone, [&](const auto& e) {
        const auto& [station, d] = e;
        if (now - d.ms < 1000) return false;
        const char* r = Record(station);
        const Box* b = r ? nullptr : BoxOf(boxes, station);
        const Amounts here = r ? Rd<Amounts>(r, 0) : b ? Total(b->box) : Amounts{};
        if ((r || b) && (here == d.now || here == d.was))
            selfcheck::Auto("stock-load", here == d.now, "station %X: a second after your last save was loaded and the guests' part put in again it has %s", station,
                            here == d.now ? "it still" : "the save's amounts again");
        return true;
    });
    const auto owed = g_ledger.Owed();
    for (const auto& [station, net] : owed) {
        char* r = Record(station);
        const Box* b = r ? nullptr : BoxOf(boxes, station);
        if (!r && !b) continue;  // not standing yet
        const Amounts was = r ? Rd<Amounts>(r, 0) : Total(b->box), to = stock::With(was, net);
        if (r) game::WriteMemory(r, to.data(), sizeof(to));
        else Change(b->box, kOwn, was, to);
        g_ledger.Paid(station);
        LOG("[stock] station %X: your last save has %s, with what guests changed since %s", station, Text(was).c_str(), Text(to).c_str());
        if (to != was) g_redone[station] = {was, to, now};
    }
}

// An order at a box: its numbers are counted beside the game and written by what changed.
bool ServeBox(const Box& b, const net::StockOrder& o, const std::vector<Pick>& picks, net::StockAnswer* a) {
    const bool open = std::any_of(picks.begin(), picks.end(), [&](const Pick& p) { return p.boxed && !p.supply && p.id == b.id; });
    const Amounts before = Total(b.box), was = Total(b.box, kOwnCopy);
    Amounts now = before, copy = was;
    std::vector<std::uint64_t*> undo;
    if (open) undo.push_back(copy.data());
    const bool granted = stock::Settle(now.data(), undo, Game(o.take), Game(o.give), [&](const Amounts& give) { now = stock::Added(now, give, b.most, Locked()); });
    if (granted) {
        Change(b.box, kOwn, before, now);
        if (open) Change(b.box, kOwnCopy, was, copy);
    }
    a->before = Wire(before), a->after = Wire(Total(b.box));
    if (granted && open) {
        const auto [it, fresh] = g_undone.try_emplace(b.id);
        if (fresh) it->second.was = was;
        it->second.now = copy, it->second.boxed = true;
    }
    return granted;
}

void Serve(int player, const net::StockOrder& o, char* mgr, const std::vector<Box>& boxes) {
    Seat& seat = g_seats[player];
    net::StockAnswer a;
    switch (seat.desk.Look(o.serial, &a)) {
        case stock::Desk<net::StockAnswer>::What::old: return;
        case stock::Desk<net::StockAnswer>::What::again: break;
        case stock::Desk<net::StockAnswer>::What::fresh: {
            char* r = Record(o.station);
            const Box* b = r ? nullptr : BoxOf(boxes, o.station);
            a = {false, o.world, o.serial, o.station, {}, {}};
            std::vector<std::uint64_t*> undo;
            if (r) {
                for (const Pick& p : Picks(mgr))
                    if (p.record == r) undo.push_back(reinterpret_cast<std::uint64_t*>(p.copy));
                const Amounts before = Rd<Amounts>(r, 0), copy = undo.empty() ? Amounts{} : Rd<Amounts>(undo[0], 0);
                a.granted = stock::Settle(reinterpret_cast<std::uint64_t*>(r), undo, Game(o.take), Game(o.give), [&](const Amounts& give) {
                    reinterpret_cast<void (*)(void*, const std::uint64_t*)>(game::Get().station_add)(r, give.data());
                });
                a.before = Wire(before), a.after = Wire(Rd<Amounts>(r, 0));
                if (a.granted && !undo.empty()) {
                    const auto [it, fresh] = g_undone.try_emplace(o.station);
                    if (fresh) it->second.was = copy;
                    it->second.now = Rd<Amounts>(undo[0], 0), it->second.times = Rd<stock::Times>(undo[0], kTimes);
                }
            }
            if (b) a.granted = ServeBox(*b, o, Picks(mgr), &a);
            if (a.granted) g_ledger.Note(o.station, Game(o.take), Game(o.give));
            seat.desk.Done(o.serial, a);
            LOG("[stock] station %X: player %d's order %u (take %s, give %s) %s: %s -> %s; %zu of your own picks open there", o.station, player, o.serial,
                Text(o.take).c_str(), Text(o.give).c_str(), !r && !b ? "is REFUSED, no such station" : a.granted ? "is done" : "is REFUSED, not enough or no room",
                Text(a.before).c_str(), Text(a.after).c_str(), undo.size());
        }
    }
    session::SendStock(player, net::EncodeStockAnswer(a));
}

void Tell(std::uint32_t world, char* mgr, const std::vector<Box>& boxes) {
    std::vector<net::Stock> all;
    const std::vector<Pick> picks = Picks(mgr);
    for (char* r : Records()) {
        Amounts least = Rd<Amounts>(r, 0);  // what your open picks may still take back is not there for the others
        for (const Pick& p : picks)
            if (p.record == r)
                for (int i = 0; i < 6; ++i) least[i] = std::min(least[i], Rd<Amounts>(p.copy, 0)[i]);
        all.push_back({Rd<std::uint32_t>(r, kId), Wire(least)});
    }
    std::vector<net::StockBox> built;
    for (const Box& b : boxes) built.push_back({b.id, b.kind, b.pos, Wire(Total(b.box))});
    for (int p = 1; p < session::kMaxPlayers; ++p) {
        if (!session::PlayerConnected(p)) continue;
        for (std::size_t at = 0; at < all.size(); at += net::kStocksMax) {
            net::Stocks s{world, ++g_seats[p].seq, g_seats[p].desk.Serial(), {}};
            s.list.assign(all.begin() + at, all.begin() + std::min(at + net::kStocksMax, all.size()));
            session::SendStock(p, net::EncodeStocks(s));
        }
        for (std::size_t at = 0; at < built.size(); at += net::kStockBoxesMax) {
            net::StockBoxes s{world, ++g_seats[p].seq, g_seats[p].desk.Serial(), {}};
            s.list.assign(built.begin() + at, built.begin() + std::min(at + net::kStockBoxesMax, built.size()));
            session::SendStock(p, net::EncodeStockBoxes(s));
        }
    }
}

void HostTick(session::StockMail& mail, char* mgr, unsigned long long now) {
    static unsigned long long s_told = 0;
    for (int p = 1; p < session::kMaxPlayers; ++p)
        if (!session::PlayerConnected(p)) g_seats[p] = {};
    const std::uint32_t world = session::World();
    if (!world || (!session::PartnerConnected() && g_ledger.Owed().empty())) return;
    // While the game saves or is about to load, an order could be in the save or not: it comes again.
    if (g_reloading || worldslot::Busy()) return;
    if (mail.orders.empty() && g_undone.empty() && now - s_told < 1000) return;
    const Lock lock(mgr);
    if (!lock) return;  // an order comes again
    const auto boxes = Boxes();
    if (!boxes) return;
    if (!Rd<int>(mgr, kPicks) && !Rd<int>(mgr, kRequests)) Redo(*boxes, now);
    for (const auto& [player, o] : mail.orders) {
        if (player <= 0 || player >= session::kMaxPlayers || !session::PlayerConnected(player)) continue;  // left: their seat is empty, and this may be a repeat
        if (o.world == world) Serve(player, o, mgr, *boxes);
        else session::SendStock(player, net::EncodeStockAnswer({false, o.world, o.serial, o.station, {}, {}}));  // of a world left since: unanswered, that menu would wait for ever
    }
    if (!g_undone.empty() && !Rd<int>(mgr, kPicks) && !Rd<int>(mgr, kRequests)) {  // your menu is through
        for (const auto& [station, u] : g_undone) {
            if (u.boxed) {
                const Box* b = BoxOf(*boxes, station);
                const Amounts here = b ? Total(b->box) : Amounts{};
                if (b && (here == u.now || here == u.was))
                    selfcheck::Auto("built-undo", here == u.now, "box %X after you cancelled: %s; a guest's order in between is %s", station, Text(here).c_str(),
                                    here == u.now ? "kept" : "LOST");
                continue;
            }
            const char* r = Record(station);
            const Amounts here = Rd<Amounts>(r, 0);
            if (!r || Rd<stock::Times>(r, kTimes) != u.times || (here != u.now && here != u.was)) continue;  // confirmed, or produced since
            selfcheck::Auto("stock-undo", here == u.now, "station %X after you cancelled: %s; a guest's order in between is %s", station, Text(here).c_str(),
                            here == u.now ? "kept" : "LOST");
        }
        g_undone.clear();
    }
    if (now - s_told >= 1000) s_told = now, Tell(world, mgr, *boxes);
}

}  // namespace

void Install() {
    const auto& a = game::Get();
    if (!a.raw_material_system || !a.station_add || !a.menu_commands || !a.menu_commands_undo || !a.menu_commands_fix) {
        LOG("[stock] an address is missing: the stations' materials stay each player's own");
        return;
    }
    if (!hooks::Create("menu_commands_fix", a.menu_commands_fix, &FixDetour, &g_fix)) g_fix = nullptr;
    LOG("[stock] %s", g_fix ? "on: a station's materials are the host's, for all" : "the hook failed: the stations' materials stay each player's own");
}

void Tick(bool ready, unsigned long long now) {
    if (!g_fix) return;
    session::StockMail mail = session::TakeStock();
    char* mgr = Manager();
    Watch(ready);
    if (session::MyPlayer() > 0 && !Guest()) {
        std::lock_guard<std::mutex> l(g_mutex);
        Forget();
    }
    if (Guest()) GuestTick(mail, ready ? mgr : nullptr, now);
    else if (ready && mgr && session::MyPlayer() == 0) HostTick(mail, mgr, now);
}

}  // namespace ds2coop::stationstock
