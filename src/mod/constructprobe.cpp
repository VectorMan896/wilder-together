#include "mod/constructprobe.hpp"
#include "mod/nativehaz.hpp"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <fstream>
#include <map>
#include <span>
#include <string>
#include <unordered_map>

#include <atomic>

#include "mod/bodies_logic.hpp"
#include "mod/edition.hpp"
#include "mod/files.hpp"
#include "mod/game.hpp"
#include "mod/history.hpp"
#include "mod/hooks.hpp"
#include "mod/likes.hpp"
#include "mod/log.hpp"
#include "mod/porters.hpp"
#include "mod/posts.hpp"
#include "mod/selfcheck.hpp"
#include "mod/session.hpp"
#include "mod/visit.hpp"
#include "mod/worldsync.hpp"
#include "net/ropehold.hpp"
#include "net/structures.hpp"

#include <cstring>
#include <mutex>
#include <optional>
#include <vector>

namespace ds2coop::constructprobe {
namespace {

constexpr unsigned long long kEveryMs = 10000;
constexpr float kRadius = 500.0f;
constexpr std::uint32_t kMaxIds = 512;
constexpr int kMaxLines = 400;

// The engine's array of u32 the collector fills: +0 count, +4 capacity, +8 data (engine heap, freed by engine_free).
struct IdArray {
    std::int32_t count = 0, capacity = 0;
    std::uint32_t* data = nullptr;
};
using CollectFn = void(__fastcall*)(IdArray* out, std::uint8_t filter, const double* pos, float radius);
using EntityFn = void(__fastcall*)(std::uint32_t id, void** out);
using FreeFn = void(__fastcall*)(void* p, std::uint32_t bytes);

struct Seen {
    double pos[3];
    unsigned long long last_ms;
};
std::unordered_map<std::uint32_t, Seen> g_seen;
unsigned long long g_next_ms = 0;
int g_lines = 0;
bool g_off = false, g_filters_logged = false;

template <class T>
T Rd(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}

// ---- the manager's register and pass (docs/re/structures.md) ----
using RegisterFn = void(__fastcall*)(void* mgr, void* obj);
using PassFn = void(__fastcall*)(void* mgr);
RegisterFn g_register = nullptr;
PassFn g_pass = nullptr;
std::atomic<int> g_reg_lines{0}, g_pass_lines{0};
std::atomic<unsigned> g_map_registered{0};

// ---- placed structures, shared (#15, #30): yours go to the others as world events, theirs are made here as another
// player's (owner 2, type 0x400 | kind). Each game's save keeps both its own and those (docs/re/structures.md). The host
// also keeps the others' in ds2coop-structures.txt (who placed it, how it lies), one file for all its saves: a line counts
// only in a world whose save brought that structure. The host's world is the one that counts (the owner, 2026-12-20: "New
// save means nothing comes from other saves"): its list goes to the guests by worldsync, and a guest asks the host for what
// it places, changes or takes down while in that world. What its own save holds and the host's list does not is hidden
// there (never taken away: the save still has it) and shown again when it leaves; the host's stay out of its save. ----
constexpr unsigned long long kCheckMs = 1000, kSettleMs = 5000;
constexpr int kMissing = 5;  // checks in a row, near it, before a structure counts as removed
constexpr double kNear = 200.0;
constexpr unsigned long long kRopeRestMs = 10000;  // a rope let go: by then it lies here and its owner has sent how theirs does
constexpr unsigned long long kRestMs = 8000;   // a new one not at rest by then goes out as it is, and again once it is
thread_local bool t_making = false;
std::mutex g_share_lock;
struct Shared {
    net::Structure s;
    std::string owner;          // theirs: who placed it
    std::uint32_t local = 0;    // its id in this game
    bool made = false;          // theirs: made (or found) since the last load
    bool seen = false;          // stood in this world since the last load
    bool stale = false;         // yours: a save was loaded and did not bring it (yet)
    int missing = 0;
    bool told = true;           // yours: the others have it. A new ladder or anchor waits until it has come to rest
    unsigned long long since = 0;          // yours, not told: first looked at
    std::vector<net::RopePoint> last;      // yours, an anchor: its rope one check ago
    bool remake = false;        // theirs: what stands here is out of date (or an older build's)
    std::uint32_t asked = 0;    // theirs, remake: the one asked to go
    bool from_file = false;     // theirs: read from the file, not heard of from a player in this run
    bool absent = false;        // not seen in this world since the file or the title screen: it may be another save's
    bool fresh = false;         // theirs, placed just now: a ladder falls here too, a building prints in full
    unsigned long long rest_ms = 0;  // theirs, a ladder that fell here or a rope let go: when to see whether it lies as its owner's does
    bool rope_again = false;    // theirs, a rope let go: it lay otherwise and was made again
    bool local_only = false;    // yours, as a guest: the host's world does not have it, so nothing about it is sent
    std::uint32_t list_id = 0;  // host: its id in the shared list, for good
    bool dropped = false;       // yours, as a guest: taken down for everyone while you were there: hidden at once
    bool own = false;           // to be taken away: a guest took down one of yours
    bool taken = false;         // theirs, as a guest: you took it down, the host is asked
    bool wear_in = false;       // s.wear came from another player: to be put on the one that stands here
    net::Materials had{};       // what the one here held at the last look (net::CountMaterials; s.materials: the group's total)
    bool counted = false;       // it was looked at since it came into this world
    std::int32_t likes_had = 0;  // the same for its likes (net::CountLikes; s.likes: the group's total)
    bool likes_counted = false;
    int level_seen = -1;        // its level at the last look, for the log
};
std::vector<Shared> g_mine, g_theirs;       // under g_share_lock
std::vector<Shared> g_removing;             // made here, to be taken away
struct Hidden {
    net::Structure s;
    bool solid = false;  // it had collision
};
std::vector<Hidden> g_hidden;               // frame thread only. Guest: your own world's, hidden while you are in the host's
net::StructureInbox g_inbox[4];             // by player
bool Hosting() { return session::Active() && session::MyPlayer() == 0; }
// Also through a short drop, when you have no player number: what you do then is asked for once the link is back.
bool Guest() { return worldsync::HostWorld() || (session::Active() && session::MyPlayer() > 0); }
// Guest: the host is asked for it (`add`: a new one, else a change to one it has). The host's own go out with its list.
void SendLocked(const Shared& x, bool add = false) {
    if (!Guest()) return;
    net::Structure s = x.s;
    s.owner = x.owner.empty() ? session::DisplayName(session::MyPlayer()) : x.owner;  // yours carry no owner
    worldsync::Ask(add ? net::AskOp::add : net::AskOp::change, net::ToEvents(s));
}
bool g_title = false;        // the title screen was up: the next world may be another save's
bool g_checked = false;      // this world was looked at since the last load: the list as it is now can go out
unsigned long long g_saved_ms = 0, g_check_ms = 0, g_list_ms = 0, g_loaded_ms = 0;
bool g_was_loading = true, g_file_read = false;

// Why a made one is not seen (2026-12-19, third test): the first 6 of yours and the first 6 made here are watched:
// their entity (by id) at once and after 10 s, the whole object (0x340 bytes) after 3 s, to compare.
struct Watch {
    void* obj;
    std::uint32_t id;
    unsigned long long t0;  // 0 until the frame thread first sees it
    int step;
    bool mine;
};
std::vector<Watch> g_watch;  // under g_share_lock
int g_watch_mine = 0, g_watch_made = 0;
// A new building's printing (docs/re/structures.md, "The printing animation"): its state, logged at each change for 20 s.
struct PrintWatch {
    std::uint32_t id;
    bool mine;
    unsigned long long t0 = 0;
    void* point = nullptr;
    std::array<int, 8> last{};
};
std::vector<PrintWatch> g_prints;  // under g_share_lock
// Your own new anchor's rope running out (#77, docs/re/structures.md 2026-12-22: yours starts at length 0, the copy at 30):
// logged 10 times a second for 15 s, to see which value grows; then for 3 minutes each time its state changes: who holds it, when it
// is let go, when it lies still (docs/re/anchor-rope.md). Two anchors a game run, new ones only (+0x9E 0): the logs
// of 12-23 01:24 and 17:29 watched 00002B93, a save's anchor registered at load, which never changed (length 30, 6 points).
struct RopeWatch {
    void* obj;
    std::uint32_t id;
    unsigned long long t0 = 0, next = 0;
    void* rope = nullptr;  // its DSFieldRope, once found among the standing ones
    std::array<std::uint32_t, 3> state{};  // at the last look: the simulation's +0x710, +0x1B8, +0x1A4
    bool mine = true;
};
std::vector<RopeWatch> g_ropes;  // under g_share_lock
int g_ropes_made = 0, g_ropes_copied = 0;  // two of yours and two copies a game run
void WatchObject(void* obj, bool mine) {
    std::lock_guard<std::mutex> l(g_share_lock);
    if (Rd<std::uint8_t>(obj, 0x10) == net::kRope && !Rd<std::uint8_t>(obj, 0x9E) && (mine ? g_ropes_made : g_ropes_copied) < 2) {
        ++(mine ? g_ropes_made : g_ropes_copied);
        RopeWatch w{obj, Rd<std::uint32_t>(obj, 0x6C)};
        w.mine = mine;
        g_ropes.push_back(w);
    }
    if (const auto kind = Rd<std::uint8_t>(obj, 0x10); kind != net::kLadder && kind != net::kRope && !Rd<std::uint8_t>(obj, 0x9E))
        g_prints.push_back({Rd<std::uint32_t>(obj, 0x6C), mine});
    int& n = mine ? g_watch_mine : g_watch_made;
    if (n >= 6) return;
    ++n;
    g_watch.push_back({obj, Rd<std::uint32_t>(obj, 0x6C), 0, 0, mine});
}

// An anchor's rope: up to 30 points of 0x20 bytes at `points` (x, y, z, w f32, +0x10 i32 type), their count i32 at
// `count` and a flag byte at count + 5. The object (0x330, 0x744) and the DSFieldRope (0x460, 0x874) have the same block.
// The points are a list with its own length at points + 0x3C0: a saved anchor has that one, but not always `count`.
void ReadPoints(const void* from, std::size_t points, std::size_t count, net::Structure* s) {
    std::int32_t n = Rd<std::int32_t>(from, points + 0x3C0);
    if (n <= 0) n = Rd<std::int32_t>(from, count);
    s->points.clear();
    if (n <= 0 || n > static_cast<std::int32_t>(net::kRopePoints)) return;
    for (std::int32_t i = 0; i < n; ++i) {
        net::RopePoint p;
        game::ReadMemory(static_cast<const char*>(from) + points + i * 0x20, p.pos, sizeof(p.pos));
        const std::int32_t type = Rd<std::int32_t>(from, points + i * 0x20 + 0x10);
        // The type is a joint of the simulated rope (0x12BC0F0), often past 255: a limit of 255 lost the whole rope, and no
        // anchor of 2026-12-22 to 12-24 was sent with one.
        bool good = type >= 0 && type <= net::kRopeJoint;
        for (int k = 0; k < 3; ++k) good &= std::fabs(p.pos[k] - s->pos[k]) < 300.0;
        if (!good) {
            static int s_logs = 0;
            if (s_logs++ < 20)
                LOG("[construct] a rope not read: point %d of %d, joint %d, at %.1f %.1f %.1f, its anchor at %.1f %.1f %.1f", i, n, type,
                    p.pos[0], p.pos[1], p.pos[2], s->pos[0], s->pos[1], s->pos[2]);
            return s->points.clear();
        }
        p.type = static_cast<std::uint16_t>(type);
        s->points.push_back(p);
    }
    s->points_flag = Rd<std::uint8_t>(from, count + 5);
}

// The rest of a standing anchor's rope, as a save keeps it (0x12EB5F0), after field_rope_refresh. +0x87A: read from a rope that
// runs; else what was read before stays.
void ReadRest(const void* c, net::Structure* s) {
    if (s->points.empty()) return s->rest.reset();
    if (!Rd<std::uint8_t>(c, 0x87A)) return;
    net::RopeRest r;
    game::ReadMemory(static_cast<const char*>(c) + 0x850, r.end.pos, sizeof(r.end.pos));
    game::ReadMemory(static_cast<const char*>(c) + 0x860, r.extra.pos, sizeof(r.extra.pos));
    const auto joint = Rd<std::int32_t>(c, 0x870);
    bool good = joint >= 0 && joint <= net::kRopeJoint;
    for (int k = 0; k < 3; ++k) good &= std::fabs(r.end.pos[k] - s->pos[k]) < 300.0 && std::fabs(r.extra.pos[k]) < 1e5f;
    if (!good) {
        static int s_logs = 0;
        if (s_logs++ < 20)
            LOG("[construct] a rope's end not read: %.1f %.1f %.1f, its anchor at %.1f %.1f %.1f; +0x860 %g %g %g, joint %d", r.end.pos[0],
                r.end.pos[1], r.end.pos[2], s->pos[0], s->pos[1], s->pos[2], r.extra.pos[0], r.extra.pos[1], r.extra.pos[2], joint);
        return s->rest.reset();
    }
    r.extra.type = static_cast<std::uint16_t>(joint);
    r.end.type = static_cast<std::uint16_t>((Rd<std::uint8_t>(c, 0x878) ? 1 : 0) | 2 | (Rd<std::uint8_t>(c, 0x87B) ? 4 : 0));
    s->rest = r;
}

// Its simulation, as the DSFieldRope reads it each frame (0x12EBBF0). Not in the entity's list.
char* RopeSim(const void* rope) {
    char* s = Rd<char*>(Rd<char*>(rope, 0x430), 0x310);
    return s ? s - 0x20 : nullptr;
}

// A player's hand is on this rope, or they climb it.
bool RopeHeld(const void* rope) { return Rd<std::uint8_t>(RopeSim(rope), 0x710) & 1; }

// Job threads. The game registers a save's structures in one burst (+0x9E set, 0 on a new one): what an earlier save
// had and this one does not bring is not in this world any more.
void ShareYours(void* obj, std::uint8_t kind) {
    if (t_making || !net::SharedStructure(kind)) return;
    Shared m;
    m.s.kind = kind;
    m.s.level = Rd<std::uint8_t>(obj, 0x70);
    m.s.id = m.local = Rd<std::uint32_t>(obj, 0x6C);
    m.s.area = Rd<std::uint16_t>(obj, 0x72);  // where it is made (0x12CD1F0)
    game::WorldTransform xf{};
    if (!game::ReadMemory(static_cast<const char*>(obj) + 0x18, &xf, sizeof(xf))) return;
    std::memcpy(m.s.pos, xf.pos, sizeof(m.s.pos));
    std::memcpy(m.s.rot, xf.rot, sizeof(m.s.rot));
    for (const net::StateField& f : net::StateFields(kind))
        game::ReadMemory(static_cast<const char*>(obj) + f.object, m.s.state.data() + f.state, f.size);
    if (kind == net::kRope) ReadPoints(obj, 0x330, 0x744, &m.s);
    m.s.wear = Rd<float>(obj, 0x84);
    if (!(m.s.wear > 0 && m.s.wear < 1e7f)) m.s.wear = 0;
    m.told = net::Settled(m.s) || !Rd<std::uint8_t>(obj, 0x9E);  // a new one at once, so it falls there too; again at rest
    m.counted = !Rd<std::uint8_t>(obj, 0x9E);  // new: its building cost counts as put in by you
    bool fresh = true;
    {
        std::lock_guard<std::mutex> l(g_share_lock);
        if (Rd<std::uint8_t>(obj, 0x9E)) {
            const unsigned long long now = GetTickCount64();
            if (now - g_saved_ms > kSettleMs)
                for (Shared& o : g_mine) o.stale = true;
            g_saved_ms = now;
            m.local_only = Guest();  // the host has it only if its list says so (Apply)
        }
        for (Shared& o : g_mine)
            if (net::SameStructure(o.s, m.s)) o.stale = false, o.local = m.local, fresh = false;
        if (fresh) {
            g_mine.push_back(m);
            if (m.told && !m.local_only) SendLocked(m, true);
        }
    }
    if (!fresh) return;
    WatchObject(obj, true);
    float length = 0;
    std::memcpy(&length, m.s.state.data(), 4);
    LOG("[construct] your %s %08X, level %u, %s (at %.1f %.1f %.1f)%s%.1f, %zu rope point(s)", net::StructureName(kind),
        m.s.id, m.s.level, m.local_only ? "is from your own save: not sent" : m.told ? "goes to the others" : "waits", m.s.pos[0], m.s.pos[1],
        m.s.pos[2], kind == net::kRope ? ", rope " : ", state ", length, m.s.points.size());
}

// New structures get id 0x2AF8 + the manager's counter (+0xB0), which starts at 0 again after a load while the saved ones
// keep their ids: two with one id, and the game finds and removes by id (logs 2026-12-19 22:39). The counter is kept
// past every id seen.
std::atomic<std::int32_t> g_next_id{0};
void KeepIdsApart(void* mgr, std::uint32_t id) {
    constexpr std::uint32_t kFirst = 0x2AF8, kMost = 0x100000;
    std::int32_t next = g_next_id.load();
    if (id >= kFirst && id < kFirst + kMost) {
        const std::int32_t want = static_cast<std::int32_t>(id - kFirst) + 1;
        while (next < want && !g_next_id.compare_exchange_weak(next, want)) {
        }
        next = std::max(next, want);
    }
    auto* counter = reinterpret_cast<volatile LONG*>(static_cast<char*>(mgr) + 0xB0);
    for (LONG now = *counter; now < next;) {
        const LONG was = InterlockedCompareExchange(counter, next, now);
        if (was == now) break;
        now = was;
    }
}

void __fastcall RegisterDetour(void* mgr, void* obj) {
    const std::uint8_t owner = Rd<std::uint8_t>(obj, 0x68);
    KeepIdsApart(mgr, Rd<std::uint32_t>(obj, 0x6C));
    if (owner == 1) ShareYours(obj, Rd<std::uint8_t>(obj, 0x10));
    if (owner == 0) {
        g_map_registered.fetch_add(1, std::memory_order_relaxed);
    } else if (g_reg_lines.fetch_add(1) < 200) {
        static const char* const kOwner[] = {"map", "yours", "another player's"};
        const double pos[3] = {Rd<double>(obj, 0x18), Rd<double>(obj, 0x20), Rd<double>(obj, 0x28)};
        LOG("[construct] registered: %s, kind %u, type 0x%X, id %08X, at %.1f %.1f %.1f; +0x95 %u +0x9E %u +0xAD %u "
            "(%u map structures registered before)",
            owner < 3 ? kOwner[owner] : "?", Rd<std::uint8_t>(obj, 0x10), Rd<std::uint32_t>(obj, 0x64),
            Rd<std::uint32_t>(obj, 0x6C), pos[0], pos[1], pos[2], Rd<std::uint8_t>(obj, 0x95), Rd<std::uint8_t>(obj, 0x9E),
            Rd<std::uint8_t>(obj, 0xAD), g_map_registered.load());
    }
    g_register(mgr, obj);
}

void __fastcall PassDetour(void* mgr) {
    if (g_pass_lines.fetch_add(1) < 100)
        LOG("[construct] own-list pass (save?): flag +0x751 was %u, %d in the list, %d in other players' list",
            Rd<std::uint8_t>(mgr, 0x751), Rd<std::int32_t>(mgr, 0x370), Rd<std::int32_t>(mgr, 0x380));
    g_pass(mgr);
}

bool Collect(std::uint8_t filter, const double* pos, IdArray* out) {
    __try {
        reinterpret_cast<CollectFn>(game::Get().construction_collect)(out, filter, pos, kRadius);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The save's writer, any thread. A guest's save leaves the host's out (docs/re/structures.md, "The save's structures"): the
// writer gets a stand-in whose record has kind 0xFF, which the game's loader steps over. Left out altogether the count at
// the save's start would be wrong, and an empty record would load as a distribution center.
bool HostsStructure(const void* point) {
    if (Rd<std::uint8_t>(point, 0x30) != 2 || session::MyPlayer() == 0) return false;
    net::Structure s;
    s.kind = Rd<std::uint8_t>(point, 0x28);
    const std::uint32_t id = Rd<std::uint32_t>(point, 0x70);
    game::ReadMemory(static_cast<const char*>(point) + 0xF0, s.pos, sizeof(s.pos));
    std::lock_guard<std::mutex> l(g_share_lock);
    for (const std::vector<Shared>* list : {&g_theirs, &g_removing})
        for (const Shared& x : *list)
            // The id as well for a ladder that moved while it fell, but never alone: two can have one id.
            if (!x.own && !x.from_file && x.s.kind == s.kind && (net::SameStructure(x.s, s) || (x.local == id &&
                std::hypot(x.s.pos[0] - s.pos[0], x.s.pos[1] - s.pos[1], x.s.pos[2] - s.pos[2]) < 10.0))) return true;
    return false;
}
struct LeftOut {
    void* const* vtable;
    char rest[0x408] = {};  // zeros: its lock is free, no owner, not being taken away
};
void __fastcall LeftOutRecord(void*, std::uint8_t* record, void*) { *record = 0xFF; }
std::uint64_t __fastcall LeftOutNothing() { return 0; }
LeftOut& StandIn() {
    static void* vtable[80];
    static LeftOut one = [] {
        for (void*& f : vtable) f = reinterpret_cast<void*>(&LeftOutNothing);
        vtable[0x118 / 8] = reinterpret_cast<void*>(&LeftOutRecord);
        return LeftOut{vtable};
    }();
    return one;
}
std::atomic<long> g_left_out{0};  // since the last line about it (ShareTick)
using SaveOneFn = bool(__fastcall*)(void* ctx, void* record, void* point, void* buffer);
SaveOneFn g_save_one = nullptr;
bool __fastcall SaveOneDetour(void* ctx, void* record, void* point, void* buffer) {
    // One the game itself skips (being taken away, or tied to something else) is not in its count: that stays as it is.
    const void* tie = Rd<const void*>(point, 0x188);
    if (point && !Rd<std::uint8_t>(point, 0x3CC) && !(tie && Rd<const void*>(tie, 0xA8)) && HostsStructure(point))
        g_left_out.fetch_add(1), point = &StandIn();
    return g_save_one(ctx, record, point, buffer);
}

// Any thread: a structure is being taken away. Reason 1 is the player's own (RemoveConstructionByPlayer sends it); the
// mod's CallRemove goes the same way, so its ids are kept.
struct TakenDown {
    std::uint32_t id;
    std::uint8_t reason;
};
std::mutex g_taken_lock;
std::vector<TakenDown> g_taken;            // others' only
std::deque<std::uint32_t> g_mod_removed;   // the last ones CallRemove was asked for
// Which effect a building prints with (0x1278D70, docs/re/structures.md, "The printing animation"): when its entity comes and it
// is being printed (+0x3B7), another player's (owner byte +0x30 is 2) gets the resource's short effect (+0x198, 2 to 3 s) and
// yours the full one (+0x190, 17 s). One another player placed a moment ago passes for yours for that choice only: the next call
// in there (0x1282B80) puts the owner back, before the function looks at it again.
using AppearFn = void(__fastcall*)(void* point);
AppearFn g_appear = nullptr;
using AppearNextFn = std::uint64_t(__fastcall*)(void* a, void* b, void* c, void* d);
AppearNextFn g_appear_next = nullptr;
thread_local char* t_owner = nullptr;
void OwnerBack() {
    if (t_owner) *t_owner = 2, t_owner = nullptr;
}
std::mutex g_full_print_lock;
std::vector<std::uint32_t> g_full_print;  // the ids here of the buildings to print in full
void AddFullPrint(std::uint32_t id) {
    std::lock_guard<std::mutex> l(g_full_print_lock);
    g_full_print.push_back(id);
}
void __fastcall AppearDetour(void* point) {
    char* owner = static_cast<char*>(point) + 0x30;
    bool full = false;
    if (*owner == 2 && Rd<std::uint8_t>(point, 0x3B7)) {
        std::lock_guard<std::mutex> l(g_full_print_lock);
        full = std::erase(g_full_print, Rd<std::uint32_t>(point, 0x70)) != 0;
    }
    if (full) {
        LOG("[print] made here %08X: prints in full, as its builder sees it", Rd<std::uint32_t>(point, 0x70));
        t_owner = owner, *owner = 1;
    }
    g_appear(point);
    OwnerBack();
}
std::uint64_t __fastcall AppearNextDetour(void* a, void* b, void* c, void* d) {
    OwnerBack();
    return g_appear_next(a, b, c, d);
}

// A story order that asks for a PCC watchtower (docs/re/structures.md, "A story order's tower"): the mission's script waits
// for "Construct", then "LevelUpEnd" (printed) of a watchtower of type 0x204, yours, within 5 m of its place. The game never
// sends the first for another player's, and the second goes out with that one's type, 0x404. For a tower copied here the
// first is sent once it stands, and both say 0x204, so one player's tower counts for everybody. The tower itself stays 0x404.
constexpr std::uint8_t kWatchtower = 4;
constexpr std::uint32_t kYourTower = 0x204, kTheirTower = 0x404, kConstruct = 0x62136E62, kLevelUpEnd = 0x61A2D4C3;
struct PointNotify {  // MsgMissionDeliveryPointNotify
    void* vtable;
    std::uint8_t sent = 0;
    std::uint8_t pad[7]{};
    std::uint16_t flags = 0x101;
    std::uint8_t pad2[6]{};
    std::uint32_t event = 0, pad3 = 0;  // its name's hash
    std::uint64_t resource = 0;
    std::uint32_t id = 0, type = 0;
    std::int32_t level = 0, unused = 0, owner = 0, quiet = 0;
};
static_assert(sizeof(PointNotify) == 0x40 && offsetof(PointNotify, event) == 0x18 && offsetof(PointNotify, id) == 0x28);
using MissionTellFn = void(__fastcall*)(void* missions, void* msg, std::int32_t to);
MissionTellFn g_mission_tell = nullptr;
std::atomic<void*> g_missions{nullptr};
struct Tower {
    std::uint32_t id;
    bool told = false;  // "Construct" was sent for it
};
std::mutex g_towers_lock;  // never held through a call into the game
std::vector<Tower> g_towers;
// True once per tower: its "Construct" is still to be sent.
bool TakeTower(std::uint32_t id) {
    std::lock_guard<std::mutex> l(g_towers_lock);
    const auto t = std::find_if(g_towers.begin(), g_towers.end(), [&](const Tower& x) { return x.id == id && !x.told; });
    if (t == g_towers.end()) return false;
    return t->told = true;
}
void SendConstruct(void* missions, std::uint32_t id, std::uint64_t resource) {
    PointNotify m{game::Get().point_notify_vtable};
    m.event = kConstruct, m.resource = resource, m.id = id, m.type = kYourTower, m.level = 1;
    bool ok = true;
    __try {
        g_mission_tell(missions, &m, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    LOG("[construct] watchtower %08X, another player's: your orders are told it was built, as if yours%s", id, ok ? "" : ": the game FAULTED");
}
void __fastcall MissionTellDetour(void* missions, void* msg, std::int32_t to) {
    g_missions = missions;
    if (Rd<void*>(msg, 0) == game::Get().point_notify_vtable) {
        auto* m = static_cast<PointNotify*>(msg);
        if (m->event == kLevelUpEnd && m->type == kTheirTower) {
            bool copy = false;
            {
                std::lock_guard<std::mutex> l(g_towers_lock);
                copy = std::any_of(g_towers.begin(), g_towers.end(), [&](const Tower& t) { return t.id == m->id; });
            }
            if (copy) {
                if (TakeTower(m->id)) SendConstruct(missions, m->id, m->resource);  // printed before the look below
                m->type = kYourTower;
                LOG("[construct] watchtower %08X, another player's: your orders are told it is printed (level %d), as if yours", m->id, m->level);
            }
        }
    }
    g_mission_tell(missions, msg, to);
}

using TakeDownFn = void(__fastcall*)(void* point, std::uint8_t reason, std::uint8_t, std::uint8_t);
TakeDownFn g_take_down = nullptr;
void __fastcall TakeDownDetour(void* point, std::uint8_t reason, std::uint8_t b, std::uint8_t c) {
    if (Rd<std::uint8_t>(point, 0x30) == 2 && !game::ReadGameState().loading) {
        const std::uint32_t id = Rd<std::uint32_t>(point, 0x70);
        std::lock_guard<std::mutex> l(g_taken_lock);
        if (std::find(g_mod_removed.begin(), g_mod_removed.end(), id) == g_mod_removed.end() && g_taken.size() < 256)
            g_taken.push_back({id, reason});
    }
    g_take_down(point, reason, b, c);
}

void* EntityOf(std::uint32_t id) {
    void* e = nullptr;
    __try {
        reinterpret_cast<EntityFn>(game::Get().construction_entity)(id, &e);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
    return e;
}

void Free(IdArray* a) {
    if (!a->data) return;
    __try {
        reinterpret_cast<FreeFn>(game::Get().engine_free)(a->data, static_cast<std::uint32_t>(a->capacity) * 4u);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    a->data = nullptr;
}

void Line(const char* what, std::uint32_t id, void* ent, const double* p, const double* me) {
    if (g_lines++ >= kMaxLines) return;
    unsigned long bit = 0;
    const bool has_bit = _BitScanForward(&bit, id >> 8);
    LOG("[construct] %s: id %08X (type %u, category bit %s%lu) %s at %.1f %.1f %.1f, %.0f m away", what, id, id & 0xFF,
        has_bit ? "" : "none ", has_bit ? bit : 0ul, ent ? game::ClassName(ent) : "(no entity)", p[0], p[1], p[2],
        std::sqrt((p[0] - me[0]) * (p[0] - me[0]) + (p[1] - me[1]) * (p[1] - me[1]) + (p[2] - me[2]) * (p[2] - me[2])));
}

using MakeFn = void*(__fastcall*)(void* unused, std::uint8_t kind);
using SetRopeFn = void(__fastcall*)(void* obj, const float* values);
using InitFn = void(__fastcall*)(void* obj, const game::WorldTransform* xf, std::uint8_t owner, int id);

// 0x12CD1F0's first instruction after the prologue: mov r10, [rip + disp] (4C 8B 15 at +0x0F): the manager global.
void* Manager() {
    const char* init = static_cast<const char*>(game::Get().construction_init);
    if (!init) return nullptr;
    std::int32_t disp = 0;
    game::ReadMemory(init + 0x12, &disp, 4);
    return Rd<void*>(init + 0x16 + disp, 0);
}

// A ladder falls only when its owner is the player at this PC, else it starts as lying (0x12E73B0, docs/re/structures.md,
// "Why a ladder did not fall"): one another player placed a moment ago passes for yours just for that question.
std::mutex g_fresh_lock;
std::vector<std::uint32_t> g_fresh;  // the ids here of the ladders to fall
void AddFresh(std::uint32_t id) {
    std::lock_guard<std::mutex> l(g_fresh_lock);
    g_fresh.push_back(id);
}
bool TakeFresh(const void* point) {
    std::lock_guard<std::mutex> l(g_fresh_lock);
    return std::erase(g_fresh, Rd<std::uint32_t>(point, 0x70)) != 0;
}
using PointInitFn = std::uint64_t(__fastcall*)(void* point);
PointInitFn g_ladder_start = nullptr;

std::uint64_t __fastcall LadderStartDetour(void* point) {
    char* owner = static_cast<char*>(point) + 0x30;
    if (*owner != 2 || !TakeFresh(point)) return g_ladder_start(point);
    *owner = 1;
    const std::uint64_t r = g_ladder_start(point);
    *owner = 2;
    LOG("[construct] ladder %08X falls here as the game does it", Rd<std::uint32_t>(point, 0x70));
    return r;
}

// An anchor another player placed a moment ago: its rope starts in their hand, not lying (docs/re/anchor-rope.md, section 2). The game
// does that for yours only, so it passes for yours just then, as a ladder does.
struct HandRope {
    std::uint32_t id;
    std::string owner;
    void* rope = nullptr;  // the DSFieldRope, once it started
    bool logged = false, waits = false;
    unsigned frames = 0, hits = 0;  // it followed, and in how many of these the game put its end elsewhere (LogRopeRay)
};
std::mutex g_hand_lock;
std::vector<HandRope> g_hand_ropes;
PointInitFn g_rope_start = nullptr;

std::uint64_t __fastcall RopeStartDetour(void* point) {
    char* owner = static_cast<char*>(point) + 0x30;
    if (*owner != 2 || !TakeFresh(point)) return g_rope_start(point);
    *owner = 1;
    const std::uint64_t r = g_rope_start(point);
    *owner = 2;
    const auto id = Rd<std::uint32_t>(point, 0x70);
    std::lock_guard<std::mutex> l(g_hand_lock);
    for (HandRope& h : g_hand_ropes)
        if (h.id == id) h.rope = point;
    LOG("[construct] rope %08X starts in its owner's hand", id);
    return r;
}

void AddHandRope(std::uint32_t id, const std::string& owner) {
    std::lock_guard<std::mutex> l(g_hand_lock);
    g_hand_ropes.push_back({id, owner});
}

bool SetRopeEnd(char* sim, const float* at) {
    __try {
        std::memcpy(sim + 0x5C0, at, 16);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// About where a player's hand is, from their body here. False: they have none here.
bool HandOf(const std::string& name, float* hand) {
    const int me = session::MyPlayer();
    void* body = nullptr;
    for (int p = 0; p < 4 && !body; ++p)
        if (p != me && session::DisplayName(p) == name) body = game::BodyInSlot(bodies::SlotOfPlayer(p + 1, me + 1));
    game::WorldTransform t{};
    if (!body || !game::GetWorldTransform(body, &t)) return false;
    for (int k = 0; k < 3; ++k) hand[k] = static_cast<float>(t.pos[k] + 0.25 * t.rot[3 + k] + 1.05 * t.rot[6 + k]);
    hand[3] = hand[2];  // as the game writes it: z once more
    return true;
}

// Such a rope is in the game's held mode with nobody at sim +0x80. 0x12C6520 then traces a line between two places it never set, and if
// that hits something it puts the rope's end there (0x12C6891) and sets sim +0x66A, which it clears at each step. Counts how often.
void LogRopeRay(HandRope& h, const char* sim) {
    if (!kDevTools || !h.logged) return;
    ++h.frames;
    if (!Rd<std::uint8_t>(sim, 0x66A) || h.hits++) return;
    float end[3] = {};
    game::ReadMemory(sim + 0x5C0, end, sizeof(end));
    LOG("[construct] rope %08X: the game put its end at %.1f %.1f %.1f instead of the hand (frame %u, +0x1B8 %08X, holder %p)", h.id, end[0], end[1], end[2],
        h.frames, Rd<std::uint32_t>(sim, 0x1B8), Rd<void*>(sim, 0x80));
}

// Frame thread, each frame: the end of such a rope is at its owner's hand, as the game keeps it at yours (0x1164020). It ends when the
// anchor is made again with the rope as it came to lie, or is gone.
void HandRopeTick() {
    std::lock_guard<std::mutex> l(g_hand_lock);
    std::erase_if(g_hand_ropes, [&](HandRope& h) {
        if (!h.rope) return false;
        char* const sim = RopeSim(h.rope);
        // It may be gone since the last frame: all of it must still be this rope.
        if (Rd<std::uint32_t>(h.rope, 0x70) != h.id || !sim || Rd<void*>(Rd<char*>(sim, 0x48), 0x350) != h.rope) {
            if (kDevTools && h.frames) LOG("[construct] rope %08X followed for %u frames, its end put elsewhere in %u", h.id, h.frames, h.hits);
            return true;
        }
        if (RopeHeld(h.rope)) return false;  // you took hold of it: its end is at your hand
        LogRopeRay(h, sim);
        float hand[4] = {};
        const bool body = HandOf(h.owner, hand);
        const bool runs = (Rd<std::uint8_t>(sim, 0x710) & 8) != 0;
        if (!h.logged && !h.waits && (!body || !runs)) h.waits = true, LOG("[construct] rope %08X waits: %s's body %d, simulation %d", h.id, h.owner.c_str(), body, runs);
        if (!body || !runs) return false;
        const double* at = nullptr;
        double anchor[3] = {};
        if (game::ReadMemory(static_cast<const char*>(h.rope) + 0xF0, anchor, sizeof(anchor))) at = anchor;
        const double far_m = at ? std::hypot(hand[0] - at[0], hand[1] - at[1], hand[2] - at[2]) : 1e9;
        if (far_m > Rd<float>(h.rope, 0x898)) return false;  // farther than the rope is long: its end stays where it was
        if (!SetRopeEnd(sim, hand)) return true;
        if (!h.logged) LOG("[construct] rope %08X follows %s's hand, %.1f m from its anchor", h.id, h.owner.c_str(), far_m);
        h.logged = true;
        return false;
    });
}

// A partner's rope that lay here and that its owner holds again (docs/re/anchor-rope.md, section 5). The game's own way for a held rope
// needs a player at sim +0x80 and marks the rope as held here (0x12C6520 traces a line between places it never set without one). So the
// rope stays a loose one, woken as the game wakes it (0x12C2CB0), and one of its joints is fixed at the owner's hand: the simulation
// keeps a fixed joint where it is (0x12C1F90) and hangs the rest from it. Nothing of a player's is written.
// The rope's joints: [[sim +0x140] +8], 0xD0 each, their count sim +0x198. A joint: +0 1 is fixed, +0x10 to +0x60 its place, now and
// before, +0xC0 bits 0 and 1 its contact.
struct LyingRope {
    std::uint32_t id;
    std::string owner;
    void* rope;
    int joint = 0;  // the one at the hand; 0: none
    unsigned long long since = 0;
    float from[3] = {};  // where the hand was then
    float lift = 0;      // how far it was from the rope
    bool checked = false;
};
std::vector<LyingRope> g_lying;  // under g_hand_lock
std::vector<std::uint32_t> g_fell;  // frame thread only: ropes that hung from a hand here and were let go, until compared
constexpr std::size_t kJointSize = 0xD0;

struct RopeJoints {
    char* data = nullptr;
    float spacing = 0;
    std::vector<net::RopeJoint> joints;
};
bool ReadJoints(const char* sim, RopeJoints* out) {
    const int n = Rd<std::int32_t>(sim, 0x198);
    out->data = Rd<char*>(Rd<char*>(sim, 0x140), 8);
    out->spacing = Rd<float>(Rd<char*>(sim, 0x128), 0x4C);
    if (!out->data || n < 3 || n > net::kRopeJoint || !(out->spacing > 0.01f && out->spacing < 1.f)) return false;
    static std::vector<char> raw;  // frame thread only
    raw.resize(n * kJointSize);
    if (!game::ReadMemory(out->data, raw.data(), raw.size())) return false;
    out->joints.resize(n);
    for (int i = 0; i < n; ++i) {
        std::int32_t fixed;
        std::memcpy(&fixed, raw.data() + i * kJointSize, 4);
        std::memcpy(out->joints[i].pos, raw.data() + i * kJointSize + 0x10, 12);
        for (float v : out->joints[i].pos)
            if (!std::isfinite(v)) return false;
        out->joints[i].fixed = fixed == 1;
    }
    return true;
}

// Moves the fixed joint from `was` to `now` (0: none) at `hand`, and keeps the simulation awake, which sleeps after 10 s of rest.
// `wake`: first all joints but the anchor's loose and the edges it bends round forgotten, as 0x12C2CB0 does.
bool HoldJoint(char* sim, const RopeJoints& r, int was, int now, const float* hand, bool wake) {
    __try {
        if (wake) {
            for (std::size_t i = 1; i < r.joints.size(); ++i) *reinterpret_cast<std::int32_t*>(r.data + i * kJointSize) = 0;
            *reinterpret_cast<std::int32_t*>(sim + 0x580) = 0;
            std::uint32_t& how = *reinterpret_cast<std::uint32_t*>(sim + 0x1A4);
            how = (how & ~0x10u) | 4;  // as when a player takes hold of it (0x1164522)
        }
        if (was && was != now) *reinterpret_cast<std::int32_t*>(r.data + was * kJointSize) = 0;
        if (now) {
            char* const j = r.data + now * kJointSize;
            for (const int at : {0x10, 0x20, 0x40, 0x50, 0x60}) std::memcpy(j + at, hand, 16);  // as 0x12C33E4 does
            j[0xC0] &= ~3;
            *reinterpret_cast<std::int32_t*>(j) = 1;
        }
        *reinterpret_cast<std::int32_t*>(sim + 0x1A0) = 0;  // frames and seconds at rest
        *reinterpret_cast<float*>(sim + 0x654) = 0;
        *reinterpret_cast<std::uint32_t*>(sim + 0x1B8) |= 1;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Frame thread: its simulation, if this is still that rope.
char* SimOf(const LyingRope& r) {
    char* const sim = RopeSim(r.rope);
    return Rd<std::uint32_t>(r.rope, 0x70) == r.id && sim && Rd<void*>(Rd<char*>(sim, 0x48), 0x350) == r.rope ? sim : nullptr;
}

// Also when you have just taken hold of it, or its simulation stopped: a joint still fixed at their hand would hold your rope there.
void LetGo(LyingRope& r) {
    RopeJoints now;
    if (char* const sim = r.joint ? SimOf(r) : nullptr; sim && ReadJoints(sim, &now) && r.joint < static_cast<int>(now.joints.size()))
        HoldJoint(sim, now, r.joint, 0, nullptr, false);
    r.joint = 0;
}

// Frame thread, each frame.
void LyingRopeTick(unsigned long long now) {
    if constexpr (!kDevTools) return;
    std::lock_guard<std::mutex> l(g_hand_lock);
    for (LyingRope& r : g_lying) {
        char* const sim = SimOf(r);
        float hand[4] = {};
        RopeJoints rope;
        // +0x1B8 bit 1: the game's own held mode, in your hand or that of a just placed one (HandRopeTick).
        if (!sim || !(Rd<std::uint8_t>(sim, 0x710) & 8) || RopeHeld(r.rope) || (Rd<std::uint32_t>(sim, 0x1B8) & 2) || !HandOf(r.owner, hand) || !ReadJoints(sim, &rope) || net::Apart(rope.joints[0].pos, hand) > Rd<float>(r.rope, 0x898)) {
            LetGo(r);
            continue;
        }
        const bool wake = r.joint < 1 || r.joint >= static_cast<int>(rope.joints.size());
        const int next = wake ? net::NearestJoint(rope.joints, hand) : net::HeldJoint(rope.joints, r.joint, hand, rope.spacing);
        // We put one joint at the hand; the game must have brought the others along. Nothing shows it if the hand was at the rope already.
        if (!wake && !r.checked && r.lift > 0.5f && next == r.joint && now - r.since > 1000 && net::Apart(r.from, hand) > 1.f) {
            const float gap = net::WidestGap(rope.joints, r.joint);
            r.checked = true;
            selfcheck::Auto("rope-regrab", gap < 0.3f, "rope %08X held again by %s, %.2f m off the rope, then %.1f m on: widest gap up to the hand %.2f m (joint %d of %zu)",
                            r.id, r.owner.c_str(), r.lift, net::Apart(r.from, hand), gap, r.joint, rope.joints.size());
        }
        if (!HoldJoint(sim, rope, wake ? 0 : r.joint, next, hand, wake)) continue;
        if (wake) {
            r.since = now, r.lift = net::Apart(rope.joints[next].pos, hand);
            std::memcpy(r.from, hand, sizeof(r.from));
            LOG("[construct] rope %08X is in %s's hand again: joint %d of %zu, %.2f m from it, +0x1B8 %08X", r.id, r.owner.c_str(), next, rope.joints.size(), r.lift,
                Rd<std::uint32_t>(sim, 0x1B8));
        }
        r.joint = next;
    }
}

// Every second: the partners' ropes that stand here and are held again. One not among them any more was let go.
void HoldLying(const std::vector<LyingRope>& held, unsigned long long now) {
    std::lock_guard<std::mutex> l(g_hand_lock);
    const auto in = [](const std::vector<LyingRope>& list, const LyingRope& r) {
        return std::any_of(list.begin(), list.end(), [&](const LyingRope& o) { return o.id == r.id && o.rope == r.rope; });
    };
    std::erase_if(g_lying, [&](LyingRope& r) {
        if (in(held, r)) return false;
        LetGo(r);
        LOG("[construct] rope %08X is let go here", r.id);
        if (r.since) g_fell.push_back(r.id);
        if (r.since && now - r.since > 3000)
            selfcheck::Ask("rope-regrab", "Did %s's climbing rope hang from their hand again after they picked it up?", r.owner.c_str());
        return true;
    });
    for (const LyingRope& r : held)
        if (!in(g_lying, r)) g_lying.push_back(r);
}

void* MakeNet(const net::Structure& s, bool fresh) {
    const auto& a = game::Get();
    void* mgr = Manager();
    if (!mgr || !a.construction_make || !a.construction_init || !g_register) return nullptr;
    game::WorldTransform xf{};
    std::memcpy(xf.pos, s.pos, sizeof(xf.pos));
    std::memcpy(xf.rot, s.rot, sizeof(xf.rot));
    const std::span<const net::StateField> fields = net::StateFields(s.kind);
    const net::StateField* const first = fields.data();
    const std::size_t count = fields.size();
    // The points as the online system gives them (0x12DF550, the object's vtable slot 2): count, flag, then x y z type.
    float rope[2 + 4 * net::kRopePoints] = {static_cast<float>(s.points.size()), static_cast<float>(s.points_flag)};
    for (std::size_t i = 0; i < s.points.size(); ++i) {
        std::memcpy(rope + 2 + i * 4, s.points[i].pos, 12);
        rope[5 + i * 4] = s.points[i].type;
    }
    const bool has_rope = s.kind == net::kRope && !s.points.empty();
    const net::RopeRest* const rest = s.rest ? &*s.rest : nullptr;
    char* obj = nullptr;
    t_making = true;
    __try {
        obj = static_cast<char*>(reinterpret_cast<MakeFn>(a.construction_make)(nullptr, s.kind));
        if (obj) {
            reinterpret_cast<InitFn>(a.construction_init)(obj, &xf, 2, -1);
            obj[0x70] = static_cast<char>(s.level);
            // As the online system fills it (0xC8DDA0): the kind's own fields (an anchor without its length had no
            // rope: 0 here, 30 m on its owner's, logs 2026-12-19), then +0x94 = 0x101.
            for (std::size_t i = 0; i < count; ++i)
                std::memcpy(obj + first[i].object, s.state.data() + first[i].state, first[i].size);
            if (has_rope) (*reinterpret_cast<SetRopeFn**>(obj))[2](obj, rope);
            if (has_rope && rest) {  // as from a save (0x125E278..0x125E31D): x y z, then z once more
                const auto put = [&](std::size_t at, const float* p) {
                    std::memcpy(obj + at, p, 12);
                    std::memcpy(obj + at + 12, p + 2, 4);
                };
                put(0x720, rest->end.pos), put(0x730, rest->extra.pos);
                *reinterpret_cast<std::int32_t*>(obj + 0x740) = rest->extra.type;
                obj[0x748] = rest->end.type & 1, obj[0x74A] = rest->end.type >> 1 & 1, obj[0x74B] = rest->end.type >> 2 & 1;
            }
            *reinterpret_cast<std::uint16_t*>(obj + 0x94) = 0x101;
            if (s.wear > 0) *reinterpret_cast<float*>(obj + 0x84) = s.wear;
            // Another player's gets its level from these (0x126FFE5), not from +0x70.
            std::memcpy(obj + 0xCC, s.materials.data(), sizeof(s.materials));
            // Once its player is near, the game's pass over other players' structures (0x1258E80) tests whether each
            // may be placed there (0x1258820) and frees the ones that fail: every ladder and anchor made so far (logs
            // 2026-12-19 21:15). +0x9D skips the test; the game sets it itself for a shared catapult shell (0x1406DF0).
            obj[0x9D] = 1;
            // Its owner from the start: the structure takes it from here as it starts (0x126F569), and so does its floating
            // label, which stayed without a name when it came a second later (the owner, 2026-12-25, a Post Box).
            porters::SetOwner(reinterpret_cast<int*>(obj + 0xE8), s.owner);
            const auto id = Rd<std::uint32_t>(obj, 0x6C);
            if (fresh) s.kind == net::kLadder || s.kind == net::kRope ? AddFresh(id) : AddFullPrint(id);
            if (fresh && s.kind == net::kRope) AddHandRope(id, s.owner);
            g_register(mgr, obj);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        obj = nullptr;
    }
    t_making = false;
    return obj;
}

// One structure of a shared kind in this world: standing (it has an entity) or waiting in one of the manager's lists.
// A standing one's component, from its object by 0x126F3D0 (docs/re/structures.md, "Owner and wear"): the owner's user
// handle (object +0xE8), which the game's label shows as a name, and what is left of it (object +0x84).
constexpr std::size_t kPointOwner = 0x1E4, kPointWear = 0x218;
// Materials (docs/re/structures.md, "Materials put into a structure"): yours, the others' list, the lock over them, the
// request to look at the level again, the level.
constexpr std::size_t kPointLikes = 0x244;  // the id of its record among the likes (docs/re/likes.md, "A building's likes")
constexpr std::size_t kPointMaterials = 0x280, kPointOthers = 0x1F8, kPointLock = 0x380, kPointRelevel = 0x3CB, kPointLevel = 0x3F5;
struct Live {
    bool materials_read = false, likes_read = false;
    net::Structure s;  // a standing ladder or anchor: all of it; else kind, id and place only
    bool standing = false, net_owned = false;
    void* point = nullptr;  // standing: its DSLadder, DSFieldRope, ...
};

// A ladder or anchor as it stands now, from its DSLadder / DSFieldRope (docs/re/structures.md). +0xF0: its world
// transform, which follows the entity until the ladder is at rest.
void ReadPoint(const void* c, net::Structure* s) {
    game::WorldTransform xf{};
    if (!game::ReadMemory(static_cast<const char*>(c) + 0xF0, &xf, sizeof(xf))) return;
    std::memcpy(s->pos, xf.pos, sizeof(s->pos));
    std::memcpy(s->rot, xf.rot, sizeof(s->rot));
    const auto put = [&](std::size_t from, std::size_t to, std::size_t size) {
        game::ReadMemory(static_cast<const char*>(c) + from, s->state.data() + to, size);
    };
    if (s->kind == net::kLadder) {
        put(0x4E0, 0, 1), put(0x4F6, 1, 1), put(0x4FB, 2, 1), put(0x4FC, 3, 1), put(0x4F8, 4, 1);
        put(0x4F4, 5, 1), put(0x4E4, 8, 4), put(0x4E8, 12, 4);
    } else if (s->kind == net::kRope) {
        put(0x898, 0, 4), put(0x830, 4, 4), put(0x840, 8, 16);
        ReadPoints(c, 0x460, 0x874, s);
        ReadRest(c, s);
    }
}

// All that is in a standing one, as the game adds it up (0x1281AE0). False: not numbers it can hold.
bool ReadMaterials(const void* c, net::Materials* out) {
    net::Materials sum{}, part{};
    const auto add = [&](const void* from, std::size_t at) {
        if (!game::ReadMemory(static_cast<const char*>(from) + at, part.data(), sizeof(part))) return false;
        for (std::int32_t v : part)
            if (v < 0 || v > 1'000'000) return false;
        net::AddMaterials(&sum, part);
        return true;
    };
    if (!add(c, kPointMaterials)) return false;
    if (const void* others = Rd<void*>(c, kPointOthers)) {
        const std::int32_t n = Rd<std::int32_t>(others, 8);
        const char* list = Rd<const char*>(others, 0x10);
        if (n < 0 || n > 256 || !add(others, 0x28)) return false;
        for (std::int32_t i = 0; i < n; ++i)
            if (!add(list + i * 0x38, 0x10)) return false;
    }
    *out = sum;
    return true;
}

// As the game's own script function does (0x12CE1D0): the amounts, then the flag; the structure's update looks whether they
// make the next level and prints it. False: not now (its lock is held), or it is gone.
bool PutMaterials(void* point, const net::Materials& add) {
    char* c = static_cast<char*>(point);
    const std::int32_t* const amounts = add.data();
    bool ok = false;
    __try {
        auto* lock = reinterpret_cast<PSRWLOCK>(c + kPointLock);
        if (!TryAcquireSRWLockExclusive(lock)) return false;
        for (int i = 0; i < 6; ++i) reinterpret_cast<std::int32_t*>(c + kPointMaterials)[i] += amounts[i];
        c[kPointRelevel] = 1;
        ReleaseSRWLockExclusive(lock);
        ok = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return ok;
}

// The manager (docs/re/structures.md): +0x60 its lock, +0xB8 the standing ones' components (kind +0x28, owner +0x30, id
// +0x70), +0x370 and +0x380 the lists of those still to be made ({i32 count, i32 capacity, object**}). The components
// are read here and not found by id: ids are not unique, and a DSLadder is not in its entity's list of components
// (it belongs to the DSConstructionComponent). False: not read now.
// `stations`: the components of the game's own postboxes, safehouses, road and monorail sections.
std::mutex g_boxes_lock;
std::vector<BuiltBox> g_boxes;
bool ReadWorld(std::vector<Live>* out, std::vector<void*>* stations = nullptr) {
    std::vector<BuiltBox> boxes;
    char* mgr = static_cast<char*>(Manager());
    if (!mgr) return false;
    auto* lock = reinterpret_cast<PSRWLOCK>(mgr + 0x60);
    if (!TryAcquireSRWLockExclusive(lock)) return false;
    const auto each = [&](std::size_t at, auto fn) {
        const std::int32_t n = std::min(Rd<std::int32_t>(mgr, at), 4096);
        void* const* list = Rd<void* const*>(mgr, at + 8);
        for (std::int32_t i = 0; list && i < n; ++i)
            if (void* o = Rd<void*>(list + i, 0)) fn(o);
    };
    each(0xB8, [&](void* c) {
        Live v;
        v.s.kind = Rd<std::uint8_t>(c, 0x28), v.s.id = Rd<std::uint32_t>(c, 0x70);
        KeepIdsApart(mgr, v.s.id);
        if (stations && Rd<std::uint8_t>(c, 0x30) == 0 && (net::MapStation(v.s.kind) || net::MapRoad(v.s.kind)))
            stations->push_back(c);
        // The game's own (owner 0) are the same in every world: never paired, hidden or taken away.
        if (!net::SharedStructure(v.s.kind) || Rd<std::uint8_t>(c, 0x30) == 0) return;
        v.standing = true, v.net_owned = Rd<std::uint8_t>(c, 0x30) == 2, v.point = c;
        ReadPoint(c, &v.s);
        v.s.wear = Rd<float>(c, kPointWear);
        if (!(v.s.wear > 0 && v.s.wear < 1e7f)) v.s.wear = 0;
        v.materials_read = net::HasMaterials(v.s.kind) && ReadMaterials(c, &v.s.materials);
        v.likes_read = likes::ReadRecord(Rd<std::uint32_t>(c, kPointLikes), &v.s.likes);
        v.s.level = Rd<std::uint8_t>(c, kPointLevel);
        if (const void* node = net::MapStation(v.s.kind) ? Rd<void*>(c, 0x258) : nullptr)
            boxes.push_back({Rd<std::uint32_t>(node, 0x20), v.s.id, {v.s.pos[0], v.s.pos[1], v.s.pos[2]}, v.net_owned});
        out->push_back(v);
    });
    for (std::size_t at : {std::size_t{0x370}, std::size_t{0x380}})
        each(at, [&](void* o) {
            Live v;
            v.s.kind = Rd<std::uint8_t>(o, 0x10), v.s.id = Rd<std::uint32_t>(o, 0x6C);
            v.net_owned = Rd<std::uint8_t>(o, 0x68) == 2;
            game::ReadMemory(static_cast<const char*>(o) + 0x18, v.s.pos, sizeof(v.s.pos));
            out->push_back(v);
        });
    ReleaseSRWLockExclusive(lock);
    std::lock_guard<std::mutex> l(g_boxes_lock);
    g_boxes.swap(boxes);
    return true;
}
// Whether the cargo in a built Post Box or safehouse keeps it standing (posts.cpp). By its id here.
bool HoldsCargo(std::uint8_t kind, std::uint32_t id, bool unshared_only) {
    if (!net::MapStation(kind)) return false;
    std::uint32_t node = 0;
    {
        std::lock_guard<std::mutex> l(g_boxes_lock);
        for (const BuiltBox& b : g_boxes)
            if (b.id == id) node = b.node;
    }
    return node && posts::KeepsBox(node, unshared_only);
}

// ---- What is paid into the game's own postboxes and safehouses (#105, docs/re/structures.md "Paid into the game's own
// stations"). The host has the total of each; a guest tells it what it paid, and every game puts in what it lacks. A guest's
// save leaves out what it got that way, and the level that came of it. Road and monorail sections (#45) go the same way, but stay
// whole in a guest's save: the game keeps a built road in three places, and they must agree. Mines go as roads do, with their fuel beside it (docs/re/mines.md). ----
struct Station {
    std::uint8_t kind = 0;
    void* point = nullptr;       // its component; another one: a world was loaded
    net::Materials total{};      // the group's
    net::Materials had{};        // all that was in it at the last look
    net::Materials mine{};       // of that, the part the save's record holds (+0x280)
    net::Materials brought{};    // guest: of that, what the others paid
    net::Materials owed{};       // host: paid by guests since the last look
    net::LevelCosts costs{};
    bool counted = false;
    int level = 0, base = 0;     // base: net::SavedLevel
    std::uint32_t list_id = 0;
    // A mine's fuel, counted as the materials are.
    net::MineFuel fuel_total{}, fuel_had{}, fuel_owed{}, fuel_seen{};
    bool fuel_counted = false;
    unsigned long long fuel_ms = 0;  // since when it is fuel_seen
    // Its checks: since when the others' materials cover a higher level; since when their fuel is in.
    unsigned long long due_ms = 0, others_ms = 0;
    int host_level = 0;
};
std::mutex g_station_lock;  // the save's thread takes it too: nothing that waits for the game's locks is called under it
std::map<std::uint32_t, Station> g_stations;  // by construction id
std::atomic<long> g_station_saves{0};
using FillFn = void(__fastcall*)(void* point, std::uint8_t* record, void* out);
FillFn g_fill = nullptr;
constexpr std::size_t kRecordLevel = 1, kRecordMaterials = 0x84;

bool ReadCosts(const void* c, net::LevelCosts* out) {
    using CostFn = void(__fastcall*)(const void* config, std::uint32_t levels, std::uint8_t kind, std::uint8_t sub, std::int32_t* out);
    const auto fn = reinterpret_cast<CostFn>(game::Get().construction_cost);
    const void* config = Rd<const void*>(c, 0x188);
    const std::uint8_t kind = Rd<std::uint8_t>(c, 0x28), sub = Rd<std::uint8_t>(c, 0x29);
    std::int32_t* const to = (*out)[0].data();
    if (!fn || !config) return false;
    __try {
        for (std::uint32_t n = 0; n < 5; ++n) fn(config, n + 1, kind, sub, to + n * 6);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The save's writer, any thread.
void __fastcall FillDetour(void* c, std::uint8_t* record, void* out) {
    if (Rd<std::uint8_t>(c, 0x30) != 0 || !net::MapStation(Rd<std::uint8_t>(c, 0x28))) return g_fill(c, record, out);
    std::lock_guard<std::mutex> l(g_station_lock);
    g_fill(c, record, out);
    const auto it = g_stations.find(Rd<std::uint32_t>(c, 0x70));
    if (it == g_stations.end() || it->second.point != c || !net::Any(it->second.brought)) return;
    const Station& x = it->second;
    net::Materials in{};
    std::memcpy(in.data(), record + kRecordMaterials, sizeof(in));
    if (net::Any(net::Less(x.mine, in))) return;  // less than there was: another world's, nothing of the others is in it
    net::Materials all = net::Less(x.had, x.mine);  // from the game's own online players
    net::AddMaterials(&all, in);
    record[kRecordLevel] = static_cast<std::uint8_t>(net::SavedLevel(record[kRecordLevel], x.base, all, x.brought, x.costs));
    in = net::Less(in, x.brought);
    std::memcpy(record + kRecordMaterials, in.data(), sizeof(in));
    g_station_saves.fetch_add(1);
}

// The title screen: the world is gone, and what the others paid with it. The host's totals stay: a guest may join from there.
void StationsAtTitle() {
    std::lock_guard<std::mutex> l(g_station_lock);
    for (auto& [id, x] : g_stations) x.counted = x.fuel_counted = false, x.brought = {}, x.point = nullptr;
}
// No session: what is paid now is nobody else's.
void StationsAlone() {
    std::lock_guard<std::mutex> l(g_station_lock);
    for (auto& [id, x] : g_stations) x.counted = x.fuel_counted = false, x.total = x.owed = {}, x.fuel_total = x.fuel_owed = {};
}

// A mine's state (DSConstructionMiningState, docs/re/mines.md), one of several the structure has: +0x10 the six amounts ever put in to
// be mined, +0x28 the worth of them used up, +0x2C bit 0: the output is made at its next update.
char* MineState(const void* c) {
    for (std::int32_t i = 0, n = std::clamp(Rd<std::int32_t>(c, 0x1A0), 0, 16); i < n; ++i)
        if (char* p = Rd<char*>(Rd<void*>(c, 0x1A8), i * 8); p && std::strstr(game::ClassName(p), "MiningState")) return p;
    return nullptr;
}
bool ReadFuel(const char* state, net::MineFuel* out) {
    if (!state || (Rd<std::uint8_t>(state, 0x2C) & 1) || !game::ReadMemory(state + 0x10, out->paid.data(), sizeof(out->paid))) return false;
    out->used = Rd<std::int32_t>(state, 0x28);
    return out->used >= 0 && out->used <= 10'000'000 && std::all_of(out->paid.begin(), out->paid.end(), [](std::int32_t v) { return v >= 0 && v <= 10'000'000; });
}
// The used-up worth first: so there is never more to be mined than there is. The game makes output only with the bit set. An add of the
// game's at the same instant can lose ours, never its own: the next look finds it missing and puts it in again.
bool PutFuel(char* state, const net::MineFuel& add) {
    __try {
        if (state[0x2C] & 1) return false;
        InterlockedExchangeAdd(reinterpret_cast<volatile LONG*>(state + 0x28), add.used);
        for (int i = 0; i < 6; ++i) InterlockedExchangeAdd(reinterpret_cast<volatile LONG*>(state + 0x10 + i * 4), add.paid[i]);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// What is left of a mine's fuel is less than one load of output: it stays in the mine, and without this each game has it. The output
// itself is made in the game of the player who mined, once. Caller holds g_station_lock.
void ShareFuel(const void* c, std::uint32_t id, Station& x, bool host, unsigned long long now) {
    char* state = MineState(c);
    net::MineFuel here;
    if (!ReadFuel(state, &here)) return;
    if (!(here == x.fuel_seen)) {
        if (x.others_ms) {  // no fuel came, but some was used up: it mined what the others had already mined
            if (here.paid == x.fuel_seen.paid)
                selfcheck::Auto("mine-once", false, "mine %X used up %d more without new fuel", id, here.used - x.fuel_seen.used);
            x.others_ms = 0;
        }
        x.fuel_seen = here, x.fuel_ms = now;
    }
    if (x.others_ms && now - x.others_ms > 30000) {
        x.others_ms = 0;
        selfcheck::Auto("mine-once", true, "mine %X has the others' fuel and made nothing of it here in 30 s, used up %d", id, here.used);
    }
    // Put in, then mined some seconds later: told only when both are done, else the others could mine it too.
    if (x.fuel_counted && now - x.fuel_ms < 10000) return;
    if (x.fuel_counted) net::AddFuel(&x.fuel_total, x.fuel_owed), x.fuel_owed = {};
    net::MineFuel gained;
    const net::MineFuel put = net::CountFuel(here, &x.fuel_total, &x.fuel_had, &x.fuel_counted, &gained);
    const auto text = [&](const char* what, const net::MineFuel& f) {
        LOG("[mine] %X: %s %d %d %d %d %d %d, used up %d; in all %d %d %d %d %d %d, used up %d", id, what, f.paid[0], f.paid[1], f.paid[2], f.paid[3],
            f.paid[4], f.paid[5], f.used, x.fuel_total.paid[0], x.fuel_total.paid[1], x.fuel_total.paid[2], x.fuel_total.paid[3],
            x.fuel_total.paid[4], x.fuel_total.paid[5], x.fuel_total.used);
    };
    if (net::Any(gained)) {
        text(host ? "you mined, the others are told: fuel" : "you mined, the host is told: fuel", gained);
        if (!host) worldsync::Ask(net::AskOp::change, {net::StationEvent({x.kind, 2, id, gained.paid, 0, true, gained.used})});
    }
    if (!net::Any(put) || !PutFuel(state, put)) return;
    net::AddFuel(&x.fuel_had, put);
    x.fuel_seen = x.fuel_had, x.others_ms = now;
    text("the others mined, put in here: fuel", put);
}

// Frame thread, every second in the world.
void ShareStations(const std::vector<void*>& points) {
    if (!g_fill) return;
    const bool host = Hosting(), in = host || worldsync::HostWorld();
    std::vector<net::ListItem> items;
    for (void* c : points) {
        const std::uint32_t id = Rd<std::uint32_t>(c, 0x70);
        const std::uint8_t kind = Rd<std::uint8_t>(c, 0x28);
        const int level = Rd<std::uint8_t>(c, kPointLevel);
        net::Materials here{}, mine{};
        net::LevelCosts costs{};
        if (!ReadMaterials(c, &here) || !game::ReadMemory(static_cast<const char*>(c) + kPointMaterials, mine.data(), sizeof(mine)) ||
            !ReadCosts(c, &costs)) continue;
        const bool road = net::MapRoad(kind), mine_site = net::Mine(kind);
        const unsigned long long now = GetTickCount64();
        const char* name = mine_site ? "mine" : kind == net::kPostBox ? "postbox" : kind == net::kRoad ? "road section" : kind == net::kMonorail ? "monorail section" : "safehouse";
        std::lock_guard<std::mutex> l(g_station_lock);
        Station& x = g_stations[id];
        if (x.point != c || net::Any(net::Less(x.mine, mine))) {  // amounts only go up: a world was loaded, or a road wore out
            if (road && x.point == c && level < x.level) {
                LOG("[construct] the game's %s %X wore out: level %d -> %d, what was paid is gone", name, id, x.level, level);
                x.list_id = 0;  // the host: a new entry, so the guests' totals start again too
            }
            x.point = c, x.brought = {}, x.counted = false, x.base = level, x.level = 0;
            if (host) x.total = {}, x.fuel_total = {};
            x.fuel_counted = false, x.due_ms = x.others_ms = 0;
        }
        x.kind = kind, x.costs = costs;
        if (net::Covered(here, costs) < level) x.base = level;
        if (level != x.level) {
            const net::Materials& next = costs[std::clamp(level, 0, 4)];
            LOG("[construct] the game's %s %X: level %d, paid into it %d %d %d %d %d %d; level %d needs %d %d %d %d %d %d in all", name, id,
                level, here[0], here[1], here[2], here[3], here[4], here[5], std::min(level + 1, 5), next[0], next[1], next[2], next[3], next[4],
                next[5]);
            x.level = level;
        }
        if (!in || (mine_site && !host && !visit::Here())) {  // a mine never in a guest's own world: its save would keep it
            x.counted = x.fuel_counted = false, x.had = here, x.mine = mine;
            continue;
        }
        if (mine_site) ShareFuel(c, id, x, host, now);
        if (x.due_ms) {  // the game itself raises the level: the same as the host's?
            const bool same = !net::LevelDue(here, costs, level) && (host || level == x.host_level);
            if (!same && !Rd<void*>(c, 0x38)) x.due_ms = now;  // it does not stand here now (no entity): it need not look
            if (same || now - x.due_ms > 120000) {
                x.due_ms = 0;
                selfcheck::Auto("mine-paid", same, "mine %X is level %d after the others' materials, the host's is %d", id, level, host ? level : x.host_level);
            }
        }
        if (x.counted) net::AddMaterials(&x.total, x.owed), x.owed = {};
        net::Materials gained{};
        const net::Materials put = net::CountMaterials(here, &x.total, &x.had, &x.counted, &gained);
        if (road && !host) {  // not what the porters of a guest's own world brought: the host's world has its own
            const net::Materials paid = net::Less(mine, x.mine);
            for (std::size_t i = 0; i < gained.size(); ++i) gained[i] = std::min(gained[i], paid[i]);
        }
        x.mine = mine;
        if (net::Any(gained)) {
            LOG("[construct] the game's %s %X: you paid %d %d %d %d %d %d: %s", name, id, gained[0], gained[1], gained[2], gained[3], gained[4],
                gained[5], host ? "the others are told" : "the host is told");
            if (!host) worldsync::Ask(net::AskOp::change, {net::StationEvent({kind, 2, id, gained})});
        }
        if (host && (!road || net::Any(x.total) || (x.fuel_counted && net::Any(x.fuel_total)))) {  // there are many road sections: only those with something in them
            if (!x.list_id) x.list_id = worldsync::NewId();
            items.push_back({x.list_id, 0, {net::StationEvent({kind, 0, id, x.total, static_cast<std::uint8_t>(mine_site ? std::min(level, 5) : 0)})}});
            if (x.fuel_counted) items.back().events.push_back(net::StationEvent({kind, 0, id, x.fuel_total.paid, 0, true, x.fuel_total.used}));
        }
        // The game forgets a level that was due while the station had no cargo: asked for again.
        if (!net::Any(put) && !net::LevelDue(here, costs, level)) continue;
        if (!PutMaterials(c, put)) continue;
        net::AddMaterials(&x.had, put), net::AddMaterials(&x.mine, put);
        if (!host) net::AddMaterials(&x.brought, put);
        if (mine_site && net::Any(put) && !x.due_ms && net::LevelDue(x.had, costs, level)) x.due_ms = now;
        if (net::Any(put))
            LOG("[construct] the game's %s %X: the others' %d %d %d %d %d %d put in here", name, id, put[0], put[1], put[2], put[3], put[4], put[5]);
    }
    if (host && !items.empty()) worldsync::Publish(worldsync::kStations, items);
}

const Live* FindLive(const std::vector<Live>& world, const Shared& x) {
    for (const Live& v : world)
        if (net::SameStructure(v.s, x.s)) return &v;
    for (const Live& v : world)
        if (x.local && v.s.kind == x.s.kind && v.s.id == x.local) return &v;
    return nullptr;
}

bool RefreshRope(void* rope) {
    const auto& a = game::Get();
    if (!a.field_rope_refresh || !a.field_rope_points) return false;
    float out[2 + 4 * 64];  // the game writes at most 30 points
    __try {
        reinterpret_cast<void(__fastcall*)(void*)>(a.field_rope_refresh)(rope);
        reinterpret_cast<void(__fastcall*)(void*, float*)>(a.field_rope_points)(rope, out);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Frame thread: a ladder or an anchor of yours as it stands now. False: it does not stand here.
bool ReadStanding(const Live* live, net::Structure* s) {
    if (!live || !live->point || live->net_owned) return false;
    if (!game::IsClass(live->point, s->kind == net::kLadder ? "DSLadder" : "DSFieldRope")) return false;
    if (s->kind == net::kRope) RefreshRope(live->point);  // failed: as the game last left it
    ReadPoint(live->point, s);
    return true;
}

void NoteModRemoved(std::uint32_t id) {
    std::lock_guard<std::mutex> l(g_taken_lock);
    g_mod_removed.push_back(id);
    if (g_mod_removed.size() > 512) g_mod_removed.pop_front();
}

bool CallRemove(std::uint32_t id) {
    auto fn = reinterpret_cast<void(__fastcall*)(std::uint32_t)>(game::Get().construction_remove);
    if (!fn) return false;
    NoteModRemoved(id);
    __try {
        fn(id);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::wstring FilePath() { return files::Path(L"ds2coop-structures.txt"); }

// The host's list of the others' structures. Caller holds g_share_lock.
void ReadFileLocked() {
    g_file_read = true;
    std::ifstream f(FilePath());
    std::string line;
    int bad = 0;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == ';') continue;
        Shared t;
        if (!net::ParseStructureLine(line, &t.s, &t.owner)) {
            ++bad;
            continue;
        }
        t.from_file = t.absent = true;
        if (std::none_of(g_theirs.begin(), g_theirs.end(), [&](const Shared& o) { return net::SameStructure(o.s, t.s); }))
            g_theirs.push_back(t);
    }
    LOG("[construct] host: %zu structure(s) of other players in ds2coop-structures.txt, %d line(s) not understood",
        g_theirs.size(), bad);
}

std::string PlacedText(const net::Structure& s) {
    char at[96];
    std::snprintf(at, sizeof(at), "%s at %.1f %.1f %.1f", net::StructureName(s.kind), s.pos[0], s.pos[1], s.pos[2]);
    return at;
}

// Written beside it first, then put in its place: a crash while writing keeps the old list.
void WriteFileLocked() {
    if (visit::Visiting()) return;  // another player's world
    const std::wstring path = FilePath(), temp = path + L".new";
    bool ok = false;
    {
        std::ofstream f(temp, std::ios::trunc);
        f << "; structures other players placed, kept by the host (Wilder Together)\n";
        for (const Shared& t : g_theirs) f << net::StructureLine(t.s, t.owner) << '\n';
        f.flush();
        ok = f.good();
    }
    if (!ok || !MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        LOG("[construct] host: ds2coop-structures.txt could not be written (error %lu)", GetLastError());
}

}  // namespace

std::vector<BuiltBox> BuiltBoxes() {
    std::lock_guard<std::mutex> l(g_boxes_lock);
    return g_boxes;
}
bool IsBuiltBox(std::uint32_t node) {
    std::lock_guard<std::mutex> l(g_boxes_lock);
    return std::any_of(g_boxes.begin(), g_boxes.end(), [&](const BuiltBox& b) { return b.node == node; });
}

void NewHost(bool world_goes) {
    std::lock_guard<std::mutex> l(g_share_lock);
    for (Shared& m : g_mine) m.local_only = true;
    // Your friends' in your own world, from when you were the host: they stay in it, hidden like yours, and in your file.
    LOG("[construct] a host's list begins: your %zu structure(s) and %zu of others' stay in your own world unless it has them",
        g_mine.size(), g_theirs.size());
    g_theirs.clear();
    if (world_goes) g_removing.clear();
    g_file_read = false;
}

void ApplyStation(int player, const net::WorldEvent& e) {
    net::StationPay s;
    if (!net::ParseStation(e, &s)) {
        LOG("[construct] player %d's payment into a station not used: not valid", player);
        return;
    }
    const bool host = Hosting();
    if (host != (s.flag == 2) || (!host && player != 0)) return;
    if (s.kind == net::kMineShelf) return posts::HostShelf(s.id, s.flag ? 0 : s.amounts[0], s.flag ? 0 : s.amounts[1]);
    std::lock_guard<std::mutex> l(g_station_lock);
    if (host) {
        const auto it = g_stations.find(s.id);
        const bool known = it != g_stations.end() && it->second.kind == s.kind;
        if (s.fuel) {
            if (known) net::AddFuel(&it->second.fuel_owed, {s.amounts, s.used});
            LOG("[mine] %X: player %d mined, used up %d%s", s.id, player, s.used, known ? "" : ", which is not known here: not counted");
            return;
        }
        if (known) net::AddMaterials(&it->second.owed, s.amounts);
        LOG("[construct] player %d paid %d %d %d %d %d %d into the game's station %X%s", player, s.amounts[0], s.amounts[1], s.amounts[2],
            s.amounts[3], s.amounts[4], s.amounts[5], s.id, known ? "" : ", which is not known here: not counted");
    } else if (s.flag == 1) {
        if (const auto it = g_stations.find(s.id); it != g_stations.end()) it->second.total = {}, it->second.fuel_total = {}, it->second.counted = it->second.fuel_counted = false;
    } else if (s.fuel) {
        net::RaiseFuel(&g_stations[s.id].fuel_total, {s.amounts, s.used});
    } else {
        net::RaiseMaterials(&g_stations[s.id].total, s.amounts);
        g_stations[s.id].host_level = s.level;
    }
}

void Apply(int player, const net::WorldEvent& e, bool add) {
    if (player < 0 || player > 3) return;
    Shared t;
    bool removed = false, bad = false;
    std::lock_guard<std::mutex> l(g_share_lock);
    if (net::Materials put; net::AddedMaterials(e, &t.s, &put)) {
        if (!Hosting()) return;  // the host's new total follows
        for (std::vector<Shared>* list : {&g_mine, &g_theirs})
            for (Shared& x : *list) {
                if (!net::SameStructure(x.s, t.s)) continue;
                net::AddMaterials(&x.s.materials, put);
                if (!x.absent) SendLocked(x);
                LOG("[construct] player %d put %d %d %d %d %d %d into the %s %08X: in it now %d %d %d %d %d %d", player, put[0],
                    put[1], put[2], put[3], put[4], put[5], net::StructureName(x.s.kind), x.s.id, x.s.materials[0],
                    x.s.materials[1], x.s.materials[2], x.s.materials[3], x.s.materials[4], x.s.materials[5]);
                return;
            }
        LOG("[construct] player %d put materials into a %s at %.1f %.1f that is not known here: not counted", player,
            net::StructureName(t.s.kind), t.s.pos[0], t.s.pos[1]);
        return;
    }
    if (std::int32_t likes = 0; net::AddedLikes(e, &t.s, &likes)) {
        if (!Hosting()) return;  // the host's new total follows
        for (std::vector<Shared>* list : {&g_mine, &g_theirs})
            for (Shared& x : *list) {
                if (!net::SameStructure(x.s, t.s)) continue;
                net::AddLikes(&x.s.likes, likes);
                if (!x.absent) SendLocked(x);
                LOG("[construct] player %d's game gave the %s %08X %d like(s): %d now", player, net::StructureName(x.s.kind), x.s.id, likes,
                    x.s.likes);
                return;
            }
        LOG("[construct] player %d's game gave likes to a %s at %.1f %.1f that is not known here: not counted", player,
            net::StructureName(t.s.kind), t.s.pos[0], t.s.pos[1]);
        return;
    }
    const std::optional<net::Structure> got = g_inbox[player].Add(e, &removed, &bad);
    if (bad) LOG("[construct] player %d's structure (kind %u) not used: not shared or not valid", player, e.guid[0]);
    if (!got) return;
    t.s = *got;
    const auto same = [&](const Shared& o) { return net::SameStructure(o.s, t.s); };
    if (Hosting() && !g_file_read) ReadFileLocked();
    const bool host = player == 0;
    const auto wear = [&](Shared& x) {  // a repair by anyone, else as the host has it
        if (removed || t.s.wear <= 0 || t.s.wear == x.s.wear || !(host || net::WearChanged(x.s.wear, t.s.wear, false))) return;
        x.s.wear = t.s.wear, x.wear_in = true;
    };
    // A box taken away takes its cargo with it (0x12724A0 deletes what is in the shared locker): one that holds any stays, and
    // goes out as a new entry, so that who took it down gets it back.
    const auto stays = [&](Shared& x) {
        if (!removed || host || !Hosting() || !HoldsCargo(x.s.kind, x.local, false)) return false;
        x.list_id = worldsync::NewId();
        LOG("[construct] player %d took down the %s %08X, which still holds cargo: it stays for everyone", player,
            net::StructureName(x.s.kind), x.local);
        return true;
    };
    if (const auto mine = std::find_if(g_mine.begin(), g_mine.end(), same); mine != g_mine.end()) {
        if (stays(*mine)) return;
        if (removed && !host) {
            LOG("[construct] player %d took down your %s %08X at %.1f %.1f", player, net::StructureName(t.s.kind), mine->s.id,
                t.s.pos[0], t.s.pos[1]);
            mine->own = true;
            g_removing.push_back(*mine);
            g_mine.erase(mine);
            return;
        }
        if (host) mine->dropped = removed && worldsync::HostWorld();
        if (host) mine->local_only = removed;  // yours, back from the host's list, or not in the host's world
        if (host && !removed) mine->s.held = t.s.held;  // CheckYours tells it again if the host has it otherwise
        if (host && !removed) net::RaiseMaterials(&mine->s.materials, t.s.materials), mine->s.likes = std::max(mine->s.likes, t.s.likes);
        return wear(*mine);
    }
    // Built just now where an older save had one: that line gave it the old one's owner, place and age, and it did not print (2026-12-30 19:36:56).
    if (Hosting() && add && !removed) {
        const auto old = std::erase_if(g_theirs, [&](const Shared& o) { return o.from_file && o.absent && same(o); });
        if (old) LOG("[construct] player %d's new %s stands where another save has one: that line of the file goes", player, net::StructureName(t.s.kind));
    }
    const auto it = std::find_if(g_theirs.begin(), g_theirs.end(), same);
    if (it != g_theirs.end() && stays(*it)) return;
    if (it != g_theirs.end()) wear(*it);
    // Only its owner says whether they hold the rope: another guest's repair carries what that guest last heard.
    if (it != g_theirs.end() && !host && it->owner != session::DisplayName(player)) t.s.held = it->s.held;
    if (!removed && it != g_theirs.end() && it->s.held != t.s.held) {
        it->s.held = t.s.held;
        g_check_ms = 0;  // done at once
        if (kDevTools) it->rest_ms = t.s.held ? 0 : GetTickCount64() + kRopeRestMs, it->rope_again = false;
        LOG("[construct] player %d's anchor %08X: its owner %s", player, t.s.id, t.s.held ? "holds the rope again" : "let go of the rope");
    }
    if (host && !removed && it != g_theirs.end()) net::RaiseMaterials(&it->s.materials, t.s.materials), it->s.likes = std::max(it->s.likes, t.s.likes);
    if (!removed && it != g_theirs.end() && it->from_file) {  // its player's world has it: so does this one
        it->from_file = it->absent = false;
        it->s.area = t.s.area;  // a line of an older build has none
    }
    if (!removed && it != g_theirs.end() && it->rest_ms && net::NeedsRemake(it->s, t.s)) {
        it->s = t.s;  // it fell here by itself: looked at once it has had the time
        it->rest_ms = GetTickCount64() + 4000;
        it->rope_again = false;  // new points: one made again from the old ones may be made again from these
        if (Hosting()) WriteFileLocked();
        return;
    }
    if (!removed && it != g_theirs.end() && net::NeedsRemake(it->s, t.s)) {
        it->s = t.s, it->remake = true, it->asked = 0, it->wear_in = false;
        if (Hosting()) WriteFileLocked();
        LOG("[construct] player %d's %s %08X lies differently now (%zu rope point(s)): made again here", player,
            net::StructureName(t.s.kind), t.s.id, t.s.points.size());
        return;
    }
    if (removed == (it == g_theirs.end())) return;  // had it, or never had it
    if (!removed && !add) {  // taken away while the change was on its way
        LOG("[construct] player %d changed a %s at %.1f %.1f that is not here any more: not used", player,
            net::StructureName(t.s.kind), t.s.pos[0], t.s.pos[1]);
        return;
    }
    if (removed) {
        g_removing.push_back(*it);
        g_theirs.erase(it);
    } else {
        t.owner = t.s.owner.empty() ? session::DisplayName(player) : t.s.owner;
        t.fresh = (t.s.kind == net::kLadder ? !net::Settled(t.s) : t.s.kind != net::kRope || t.s.points.empty()) && (Hosting() || worldsync::HostWorld());
        if (t.fresh) g_check_ms = 0;  // made at once
        std::erase_if(g_removing, [&](const Shared& o) { return !o.own && same(o); });  // it stays
        g_theirs.push_back(t);
    }
    if (Hosting()) WriteFileLocked();
    LOG("[construct] player %d's %s %08X %s (at %.1f %.1f %.1f, at rest %d, %zu rope point(s)); %zu of others known", player,
        net::StructureName(t.s.kind), t.s.id, removed ? "was removed" : "arrived", t.s.pos[0], t.s.pos[1], t.s.pos[2],
        net::Settled(t.s), t.s.points.size(), g_theirs.size());
}

namespace {

bool Near(const net::Structure& s, const double* me) {
    if (net::OtherMap(s.area, game::CurrentArea())) return false;
    const double d[3] = {s.pos[0] - me[0], s.pos[1] - me[1], s.pos[2] - me[2]};
    return d[0] * d[0] + d[1] * d[1] + d[2] * d[2] < kNear * kNear;
}

// Whether a structure that stood here is gone: not found in kMissing checks while you are near it.
bool Gone(Shared* x, const Live* live, const double* me) {
    if (live) {
        x->seen |= live->standing, x->missing = 0;
        return false;
    }
    return x->seen && Near(x->s, me) && ++x->missing >= kMissing;
}

// What is left of one that stands here, with the others (g_share_lock held).
void ShareWear(Shared& x, const Live* live) {
    if (!live || !live->standing || live->s.wear <= 0) return;
    if (x.wear_in) {
        x.wear_in = false;
        if (x.s.wear > 0) game::WriteMemory(static_cast<char*>(live->point) + kPointWear, &x.s.wear, sizeof(float));
        LOG("[construct] %s %08X: wear %.0f here, %.0f from the others", net::StructureName(x.s.kind), live->s.id, live->s.wear, x.s.wear);
    } else if (net::WearChanged(x.s.wear, live->s.wear, Hosting()) ||
               (Hosting() && live->s.wear < x.s.wear && nativehaz::FloodLoss(live->point))) {
        const bool known = x.s.wear > 0;
        x.s.wear = live->s.wear;
        if (known && x.told && !x.local_only && !x.absent) SendLocked(x);
    }
}

// The materials in one that stands here, with the others (g_share_lock held). The host has the total: it tells everyone when
// it grows; a guest tells the host what it put in.
void ShareMaterials(Shared& x, const Live* live) {
    if (!live || !live->standing || !live->materials_read) return;
    if (x.local_only || x.absent) {
        x.counted = false;
        return;
    }
    const net::Materials& here = live->s.materials;
    const net::Materials before = x.s.materials;
    net::Materials gained{};
    const net::Materials put = net::CountMaterials(here, &x.s.materials, &x.had, &x.counted, &gained);
    const char* name = net::StructureName(x.s.kind);
    if (live->s.level != x.level_seen) {
        LOG("[construct] %s %08X: level %d here, materials in it %d %d %d %d %d %d", name, live->s.id, live->s.level, here[0],
            here[1], here[2], here[3], here[4], here[5]);
        x.level_seen = live->s.level;
    }
    if (net::Any(gained))
        LOG("[construct] %s %08X: you put in %d %d %d %d %d %d: sent", name, live->s.id, gained[0], gained[1], gained[2],
            gained[3], gained[4], gained[5]);
    if (Hosting() && x.s.materials != before && x.told) SendLocked(x);
    else if (Guest() && net::Any(gained)) worldsync::Ask(net::AskOp::change, {net::MaterialsAdded(x.s, gained)});
    if (!net::Any(put) || !PutMaterials(live->point, put)) return;
    net::AddMaterials(&x.had, put);
    LOG("[construct] %s %08X: the others' %d %d %d %d %d %d put in here", name, live->s.id, put[0], put[1], put[2], put[3],
        put[4], put[5]);
}

// Its likes, the same way: the host has the total, a guest tells it what its own game added.
void ShareLikes(Shared& x, const Live* live) {
    if (!live || !live->standing || !live->likes_read) return;
    if (x.local_only || x.absent) {
        x.likes_counted = false;
        return;
    }
    const bool first = !x.likes_counted;
    const std::int32_t before = x.s.likes;
    std::int32_t gained = 0;
    const std::int32_t put = net::CountLikes(live->s.likes, &x.s.likes, &x.likes_had, &x.likes_counted, &gained);
    const char* name = net::StructureName(x.s.kind);
    if (first || gained)
        LOG("[construct] %s %08X: %d like(s) here (%d more), %d with everyone's", name, live->s.id, live->s.likes, gained, x.s.likes);
    if (Hosting() && x.s.likes != before && x.told) SendLocked(x);
    else if (Guest() && gained) worldsync::Ask(net::AskOp::change, {net::LikesAdded(x.s, gained)});
    const std::uint32_t record = Rd<std::uint32_t>(live->point, kPointLikes);
    if (put <= 0 || !likes::AddToRecord(record, put)) return;
    net::AddLikes(&x.likes_had, put);
    std::int32_t now = 0;
    const bool read = likes::ReadRecord(record, &now);
    LOG("[construct] %s %08X: the others' %d like(s) added, the game has %d now%s", name, live->s.id, put, now, read ? "" : " (NOT read)");
}

std::string RestText(const net::Structure& s) {
    if (!s.rest) return "; its end not known";
    const net::RopePoint &e = s.rest->end, &l = s.points.back();
    char b[160];
    std::snprintf(b, sizeof(b), "; its end at %.1f %.1f %.1f, %.1f m from its last point, bits %X", e.pos[0], e.pos[1], e.pos[2],
                  std::hypot(e.pos[0] - l.pos[0], e.pos[1] - l.pos[1], e.pos[2] - l.pos[2]), e.type);
    return b;
}

// Frame thread, in the world: your new ladders and anchors (sent when placed) go to the others again once they have come to rest, an anchor's
// rope again when it came to lie elsewhere. An anchor just planted has no rope points until the rope is let out: it
// goes at once (it waited the whole kRestMs, test 2026-12-19 23:13).
void CheckYours(const std::vector<Live>& world, const double* me, unsigned long long now) {
    std::vector<Shared> look;
    {
        std::lock_guard<std::mutex> l(g_share_lock);
        for (Shared& m : g_mine) {
            if ((m.s.kind != net::kLadder && m.s.kind != net::kRope) || m.local_only || m.absent) continue;
            if (!m.told && !m.since) m.since = now;
            if (m.s.held || (Near(m.s, me) && (!m.told || m.s.kind == net::kRope || !net::Settled(m.s)))) look.push_back(m);
        }
    }
    for (Shared& x : look) {
        net::Structure live = x.s;
        const bool read = ReadStanding(FindLive(world, x), &live), late = !x.told && now - x.since > kRestMs;
        live.held = read && x.told && live.kind == net::kRope && RopeHeld(FindLive(world, x)->point);
        // A rope that lay and is in your hand again, or not any more (also when it stands here no longer: you are far away): told at once.
        if (kDevTools && live.held != x.s.held && net::Settled(x.s)) {
            std::lock_guard<std::mutex> l(g_share_lock);
            const auto it = std::find_if(g_mine.begin(), g_mine.end(), [&](const Shared& m) { return net::SameStructure(m.s, x.s); });
            if (it != g_mine.end()) {
                it->s.held = live.held;
                SendLocked(*it);
                LOG("[construct] your anchor %08X: you %s", x.local, live.held ? "hold its rope again: told" : read ? "let go of its rope: told" : "are away from its rope: told");
            }
        }
        if (!read && !late) continue;
        // Not while you hold the rope: the others would take theirs away and make it again at each stop you make (2026-12-28 18:45:45).
        if (live.kind == net::kRope && read && x.told && RopeHeld(FindLive(world, x)->point)) continue;
        // A rope still swinging or carried: wait for two checks that agree.
        const std::vector<net::RopePoint> path = net::RopePath(live);
        const bool still = live.kind != net::kRope || !net::RopeMoved(x.last, path, 0.1f);
        std::lock_guard<std::mutex> l(g_share_lock);
        const auto it = std::find_if(g_mine.begin(), g_mine.end(), [&](const Shared& m) { return net::SameStructure(m.s, x.s); });
        if (it == g_mine.end()) continue;
        it->last = path;
        if (x.told ? !still || !net::NeedsRemake(x.s, live) : !late && !(still && (live.kind == net::kRope || net::Settled(live)))) continue;
        it->s = live, it->told = true;
        SendLocked(*it, !x.told);
        LOG("[construct] your %s %08X goes to the others%s after %.1f s: read %d, at rest %d, %zu rope point(s), at %.1f "
            "%.1f %.1f, along %.2f %.2f %.2f%s",
            net::StructureName(live.kind), x.local, x.told ? " again" : "", x.since ? (now - x.since) / 1000.0 : 0.0, read,
            net::Settled(live), live.points.size(), live.pos[0], live.pos[1], live.pos[2], live.rot[0], live.rot[1],
            live.rot[2], live.kind == net::kRope ? RestText(live).c_str() : "");
        if (!x.told) history::Note(session::MyPlayer(), "built", PlacedText(live));
    }
}

void RemoveLocked(const Shared& x) {
    if (Guest()) worldsync::Ask(net::AskOp::remove, {net::ToEvent(x.s, true)});
}

// Host: the list as it is now. Frozen from a load until this world was looked at: what is not back yet is not gone.
void PublishLocked() {
    std::vector<net::ListItem> items;
    const auto put = [&](Shared& x, const std::string& owner) {
        if (!x.list_id) x.list_id = worldsync::NewId();
        net::Structure s = x.s;
        s.owner = owner;
        items.push_back({x.list_id, 0, net::ToEvents(s)});
    };
    for (Shared& m : g_mine)
        if (m.told && !m.absent) put(m, session::DisplayName(0));
    for (Shared& t : g_theirs)
        if (!t.absent) put(t, t.owner);
    worldsync::Publish(worldsync::kStructures, items);
}

// Guest: what stands in your world and is not in the host's is hidden there, without its collision; shown again once you
// are out of the host's world, or its list has it. Never one you may be standing on, unless it was taken down.
void HideYours(const std::vector<Live>& world, const double* me) {
    const bool in = worldsync::HostWorld();
    if (!in && g_hidden.empty()) return;
    struct Look {
        const Live* live;
        bool hosts, dropped;  // the host's world has it; it was taken down there just now
    };
    std::vector<Look> look;  // the game is called without the lock
    for (const Live& v : world) {
        if (!v.standing || !net::SharedStructure(v.s.kind)) continue;
        std::lock_guard<std::mutex> l(g_share_lock);
        const auto same = [&](const Shared& x) { return net::SameStructure(x.s, v.s) || (x.local == v.s.id && x.s.kind == v.s.kind); };
        const bool hosts = std::any_of(g_theirs.begin(), g_theirs.end(), same) || std::any_of(g_removing.begin(), g_removing.end(), same) ||
                           std::any_of(g_mine.begin(), g_mine.end(), [&](const Shared& m) { return !m.local_only && same(m); });
        look.push_back({&v, hosts, std::any_of(g_mine.begin(), g_mine.end(), [&](const Shared& m) { return m.dropped && same(m); })});
    }
    int hid = 0, shown = 0;
    for (const auto& [live, hosts, dropped] : look) {
        const Live& v = *live;
        const auto known = std::find_if(g_hidden.begin(), g_hidden.end(), [&](const Hidden& h) { return net::SameStructure(h.s, v.s); });
        const char* at = Rd<const char*>(v.point, 0x38);
        if (!at) continue;
        void* entity = const_cast<char*>(at) - 0x20;
        if (in && !hosts) {
            const double d = std::hypot(v.s.pos[0] - me[0], v.s.pos[1] - me[1], v.s.pos[2] - me[2]);
            if (game::EntityHiddenOverride(entity) || (!dropped && d < (v.s.kind == net::kBridge || v.s.kind == net::kChiralBridge ? 60.0 : 25.0))) continue;
            const bool solid = game::EntityCollision(entity);
            if (!game::SetEntityHidden(entity, true)) continue;
            if (solid) game::SetEntityCollision(entity, false);
            if (known == g_hidden.end()) g_hidden.push_back({v.s, solid}), ++hid;
            else known->solid |= solid;  // it came back from far away as a new entity
        } else if (known != g_hidden.end()) {
            game::SetEntityHidden(entity, false);
            if (known->solid) game::SetEntityCollision(entity, true);
            g_hidden.erase(known);
            ++shown;
        }
    }
    // Not standing now (far away, or a save was loaded): it comes back as the game makes it, shown.
    if (!in) g_hidden.clear();
    if (hid || shown)
        LOG("[construct] your own world's structures: %d hidden, %d shown again; %zu hidden in the host's world", hid, shown, g_hidden.size());
}

// Frame thread: a partner's rope that was let go here lies as its owner's does, or it is made again from their points, once.
void CompareRest(const net::Structure& theirs, void* point, unsigned long long now) {
    net::Structure here = theirs;
    here.points.clear(), here.rest.reset();
    RefreshRope(point);
    ReadPoint(point, &here);
    const float apart = net::RopeApart(here, theirs);
    const bool same = apart >= 0 && apart < 1.f;
    std::lock_guard<std::mutex> l(g_share_lock);
    const auto it = std::find_if(g_theirs.begin(), g_theirs.end(), [&](const Shared& t) { return net::SameStructure(t.s, theirs); });
    if (it == g_theirs.end() || it->s.held) return;
    const bool fell = std::erase(g_fell, it->local) != 0;
    LOG("[construct] rope %08X after it was let go: at most %.1f m from its owner's%s", it->local, apart, same || it->rope_again ? "" : ": made again");
    if (!same && !it->rope_again) {
        it->remake = it->rope_again = true, it->asked = 0;
        it->rest_ms = now + kRopeRestMs;
        return;
    }
    if (!fell && !it->rope_again) return;  // it never moved here
    selfcheck::Auto("rope-rest", same, "rope %08X, let go by %s, lies at most %.1f m from its owner's%s", it->local, it->owner.c_str(), apart,
                    it->rope_again ? ", made again once" : ", without being made again");
}

// Frame thread, in the world: makes what is missing of theirs, takes away what was removed, tells the others what
// went here. Yours count by your game; another's is dropped for everyone only by its owner or the host.
void CheckWorld(const std::vector<Live>& world, const double* me, unsigned long long now) {
    std::vector<std::pair<net::Structure, bool>> make;  // and whether it was placed just now
    std::vector<LyingRope> held;
    std::vector<std::pair<net::Structure, void*>> rests;  // ropes let go a while ago, and theirs here
    std::vector<std::uint32_t> remove;
    std::vector<TakenDown> taken;
    {
        std::lock_guard<std::mutex> l(g_taken_lock);
        taken.swap(g_taken);
    }
    {
        std::lock_guard<std::mutex> l(g_share_lock);
        for (const TakenDown& d : taken) {
            const auto it = std::find_if(g_theirs.begin(), g_theirs.end(), [&](const Shared& t) { return t.local == d.id; });
            // Many at once is not a player's work (a world unloading, the game's own cleaning up): nothing is asked.
            const bool ask = it != g_theirs.end() && Guest() && d.reason == 1 && !it->taken && taken.size() <= 3;
            LOG("[construct] another player's structure %08X is taken down here (reason %u)%s", d.id, d.reason,
                ask ? ": the host is asked to take it away for everyone" : "");
            if (ask) it->taken = true, RemoveLocked(*it);
        }
        std::erase_if(g_mine, [&](Shared& m) {
            const Live* live = FindLive(world, m);
            const bool gone = Gone(&m, live, me);
            if (m.absent && live && net::SameStructure(live->s, m.s)) {
                m.absent = false;
            }
            ShareWear(m, live), ShareMaterials(m, live), ShareLikes(m, live);
            if (!gone && !(m.stale && now - g_saved_ms > kSettleMs)) return false;
            const bool keep = !gone && Guest() && !m.local_only;  // it still stands in the host's world: made again as one of theirs
            if (keep) {
                Shared t = m;
                t.owner = session::DisplayName(session::MyPlayer());
                t.made = t.seen = t.stale = t.counted = t.likes_counted = false, t.missing = 0, t.local = 0;
                g_theirs.push_back(t);
            } else if (!m.local_only) {
                RemoveLocked(m);
            }
            LOG("[construct] your %s %08X is gone (%s): %s", net::StructureName(m.s.kind), m.s.id,
                gone ? "removed or worn away" : "not in the save you loaded",
                keep ? "the host still has it" : m.local_only ? "it was only in your own world" : "the others are told");
            return true;
        });
        const std::size_t before = g_theirs.size();
        int elsewhere = 0;
        std::erase_if(g_theirs, [&](Shared& t) {
            const Live* live = FindLive(world, t);
            if (t.absent) {
                if (!live || !live->net_owned) return false;
                t.absent = false;
                LOG("[construct] %s's %s at %.1f %.1f is in this save: shared", t.owner.c_str(),
                    net::StructureName(t.s.kind), t.s.pos[0], t.s.pos[1]);
            }
            if (live && live->net_owned) t.local = live->s.id;
            // On the other continent: made once you are there (2026-12-27: the host's in Australia were made in the guest's Mexico).
            if (!live && net::OtherMap(t.s.area, game::CurrentArea())) {
                ++elsewhere;
                return false;
            }
            if (t.taken) return false;  // the host's list says when it is gone
            if (t.s.held && Hosting()) {  // a guest that left while holding it cannot say so
                bool here = false;
                for (int p = 1; p < 4; ++p) here |= session::PlayerConnected(p) && session::DisplayName(p) == t.owner;
                if (!here) t.s.held = false, t.rest_ms = kDevTools ? now + kRopeRestMs : t.rest_ms;
            }
            if (kDevTools && t.s.held && !t.remake && live && live->net_owned && live->standing) held.push_back({live->s.id, t.owner, live->point});
            if (t.s.kind == net::kRope && t.rest_ms && now > t.rest_ms && !t.remake && live && live->net_owned && live->standing) {
                if (RopeHeld(live->point)) t.rest_ms = now + 4000;  // you hang on it: once you let go
                else t.rest_ms = 0, rests.push_back({t.s, live->point});
            }
            if (live && live->net_owned && live->standing &&
                porters::SetOwner(reinterpret_cast<int*>(static_cast<char*>(live->point) + kPointOwner), t.owner))
                LOG("[construct] %s %08X carries its owner's name: \"%s\"", net::StructureName(t.s.kind), live->s.id, t.owner.c_str());
            ShareWear(t, live), ShareMaterials(t, live), ShareLikes(t, live);
            // First seen since a load: one the save brought back may be out of date (upright, or without its rope).
            if (live && live->net_owned && !t.made && !t.remake) {
                if (!live->standing) return false;  // looked at once it stands
                t.remake = net::Outdated(live->s, t.s), t.asked = 0;
            }
            if (t.s.kind == net::kLadder && t.rest_ms && now > t.rest_ms && net::Settled(t.s) && live && live->standing) {
                t.rest_ms = 0;
                t.remake = net::Outdated(live->s, t.s), t.asked = 0;
                LOG("[construct] ladder %08X fell %s; here at %.2f %.2f %.2f, theirs %.2f %.2f %.2f", live->s.id,
                    t.remake ? "another way than its owner's: made again" : "as its owner's did", live->s.pos[0], live->s.pos[1],
                    live->s.pos[2], t.s.pos[0], t.s.pos[1], t.s.pos[2]);
            }
            if (t.remake && live && live->net_owned) {
                if (t.s.kind == net::kRope && live->standing && RopeHeld(live->point)) return false;  // you hang on it: once you let go
                if (live->standing && t.asked != live->s.id) remove.push_back(t.asked = live->s.id);
                t.made = true;
                return false;
            }
            if (!live && (!t.made || t.remake)) make.push_back({t.s, t.fresh}), make.back().first.owner = t.owner, t.missing = 0, t.seen = t.counted = t.likes_counted = false;
            t.remake = false;
            t.made = true;
            if (!Gone(&t, live, me)) return false;
            if (!Hosting()) {  // worn away or lost here only: the host still has it
                LOG("[construct] %s's %s at %.1f %.1f is gone here but not in the host's world: made again", t.owner.c_str(),
                    net::StructureName(t.s.kind), t.s.pos[0], t.s.pos[1]);
                t.made = t.seen = false, t.missing = 0;
                return false;
            }
            LOG("[construct] %s's %s is gone here: off the host's list", t.owner.c_str(), net::StructureName(t.s.kind));
            return true;
        });
        static int s_elsewhere = 0;
        if (elsewhere != s_elsewhere)
            LOG("[construct] %d of the others' structure(s) are on the other continent: not made here", s_elsewhere = elsewhere);
        if (Hosting() && g_theirs.size() != before) WriteFileLocked();
        g_checked = true;
        std::erase_if(g_removing, [&](const Shared& t) {
            const Live* live = FindLive(world, t);
            if (!live || live->net_owned == t.own) return true;
            // Pieces the host does not have yet would go with it: it stands until they are out.
            if (live->standing && HoldsCargo(t.s.kind, live->s.id, true)) return false;
            if (live->standing) remove.push_back(live->s.id);
            return live->standing;  // one that still waits to be made is taken away once it stands
        });
    }
    if (kDevTools) HoldLying(held, now);
    for (const auto& [s, point] : rests) CompareRest(s, point, now);
    for (std::uint32_t id : remove) LOG("[construct] taking away %08X: %s", id, CallRemove(id) ? "asked" : "FAILED");
    for (const auto& [s, fresh] : make) {
        void* obj = MakeNet(s, fresh);
        LOG("[construct] another player's %s %08X %s here (at %.1f %.1f %.1f), owner \"%s\" %08X%s", net::StructureName(s.kind), s.id,
            obj ? "made" : "NOT made", s.pos[0], s.pos[1], s.pos[2], s.owner.c_str(), Rd<std::uint32_t>(obj, 0xE8), obj ? "" : ": an address is missing or the game faulted");
        if (!obj) continue;
        for (int pl = 1; fresh && pl < net::kMaxPlayers; ++pl)
            if (session::PlayerConnected(pl) && session::PlayerName(pl) == s.owner) history::Note(pl, "built", PlacedText(s));
        const std::uint32_t id = Rd<std::uint32_t>(obj, 0x6C);
        if (s.kind == kWatchtower) {
            std::lock_guard<std::mutex> l(g_towers_lock);
            g_towers.push_back({id});
        }
        {
            std::lock_guard<std::mutex> l(g_share_lock);
            for (Shared& t : g_theirs)
                if (net::SameStructure(t.s, s)) {
                    t.local = id;
                    if (t.fresh && s.kind == net::kLadder) t.rest_ms = now + 8000;
                    t.fresh = false;
                }
        }
        WatchObject(obj, false);
    }
}

// Every second: a tower copied here that stands by now.
void TellTowers(const std::vector<Live>& world) {
    void* missions = g_missions;
    if (!missions || !g_mission_tell) return;
    for (const Live& v : world) {
        if (!v.standing || !v.net_owned || v.s.kind != kWatchtower) continue;
        const char* info = Rd<const char*>(v.point, 0xA0);
        if (info && Rd<std::uint32_t>(info, 0x168) == kTheirTower && TakeTower(v.s.id))
            SendConstruct(missions, v.s.id, Rd<std::uint64_t>(info, 8));
    }
}

void ShareTick(void* local_entity, unsigned long long now) {
    const auto state = game::ReadGameState();
    if (state.loading) {
        g_was_loading = true;
        if (state.hi & (1ull << 3)) g_title = true, StationsAtTitle();
    }
    if (const long n = g_left_out.exchange(0)) LOG("[construct] %ld of the host's structure(s) left out of your save", n);
    if (const long n = g_station_saves.exchange(0)) LOG("[construct] %ld time(s) what the others paid into the game's stations was left out of your save", n);
    if (!session::Active()) StationsAlone();
    {
        std::lock_guard<std::mutex> l(g_share_lock);
        if (!session::Active() && g_hidden.empty() && g_removing.empty()) return;
        if (state.loading) {
            g_checked = false;
            std::lock_guard<std::mutex> t(g_taken_lock);
            g_taken.clear();
        }
        if (Hosting() && !g_file_read) ReadFileLocked();
        if (Hosting() && g_checked && now - g_list_ms >= 250) g_list_ms = now, PublishLocked();
    }
    if (state.loading) {
        return;
    }
    if (g_was_loading) {  // another world, maybe: each is looked for again
        g_was_loading = false, g_loaded_ms = now;
        std::lock_guard<std::mutex> l(g_share_lock);
        // From the title it may be another save, or a new game. The newest save is already loaded behind the title, and
        // Continue registers nothing again (logs 2026-12-20 00:04, 00:19), so neither shows by a missing burst: every
        // structure counts as absent until it is seen in this world, and the first check tells the others.
        const bool title = g_title && !Guest();
        g_title = false;
        // The same for yours when a save was loaded from the pause menu: one without any structure of yours brings no burst either, and a guest
        // got a watchtower the host had built after that save (2026-12-30 02:40:01).
        static std::uint32_t s_world = 0;
        const bool other_save = !Guest() && session::World() != s_world;
        s_world = session::World();
        for (std::vector<Shared>* list : {&g_mine, &g_theirs})
            for (Shared& x : *list) {
                x.counted = x.likes_counted = false, x.level_seen = -1;
                if (!Guest()) x.s.materials = {}, x.s.likes = 0;  // what the host's loaded save has in it counts
            }
        for (Shared& x : g_mine) {
            x.made = x.seen = false, x.missing = 0, x.wear_in = Guest() && !x.local_only;
            x.absent |= title || other_save;
        }
        for (Shared& x : g_theirs) {
            x.made = x.seen = false, x.missing = 0, x.local = 0, x.wear_in = Guest();
            x.from_file |= title;
            x.absent = !Guest() && x.from_file;
        }
        if (other_save && !title && !g_mine.empty()) LOG("[construct] another save: %zu structure(s) of yours count once they are seen in it", g_mine.size());
        if (title) LOG("[construct] a world from the title screen: %zu of yours and %zu of others' count once they are seen in it",
                       g_mine.size(), g_theirs.size());
    }
    if (!local_entity || state.cutscene || now - g_loaded_ms < kSettleMs || now - g_check_ms < kCheckMs) return;
    g_check_ms = now;
    game::WorldTransform me{};
    std::vector<Live> world;
    std::vector<void*> stations;
    if (game::GetWorldTransform(local_entity, &me) && ReadWorld(&world, &stations))
        ShareStations(stations), TellTowers(world), CheckYours(world, me.pos, now), CheckWorld(world, me.pos, now), HideYours(world, me.pos);
}
}  // namespace

void Install() {
    const auto& a = game::Get();
    int n = 0;
    n += a.construction_register &&
         hooks::Create("construction_register", reinterpret_cast<RegisterFn>(a.construction_register), &RegisterDetour, &g_register);
    n += a.construction_pass && hooks::Create("construction_pass", reinterpret_cast<PassFn>(a.construction_pass), &PassDetour, &g_pass);
    LOG("[construct] %d of 2 manager hooks made (register, own-list pass)", n);
    LOG("[construct] payments into the game's own postboxes and safehouses are %s", a.construction_cost && a.construction_fill &&
        hooks::Create("construction_fill", reinterpret_cast<FillFn>(a.construction_fill), &FillDetour, &g_fill) ? "shared" : "NOT shared (no hook)");
    LOG("[construct] a guest's save: the host's structures %s; one you take down in the host's world %s",
        a.construction_save_one && hooks::Create("construction_save_one", reinterpret_cast<SaveOneFn>(a.construction_save_one),
            &SaveOneDetour, &g_save_one) ? "stay out of it" : "are KEPT in it (no hook)",
        a.construction_take_down && hooks::Create("construction_take_down", reinterpret_cast<TakeDownFn>(a.construction_take_down),
            &TakeDownDetour, &g_take_down) ? "goes for everyone" : "is made again (no hook)");
    LOG("[construct] the others' new buildings here %s", a.construction_appear && a.construction_appear_next &&
        hooks::Create("construction_appear_next", reinterpret_cast<AppearNextFn>(a.construction_appear_next), &AppearNextDetour, &g_appear_next) &&
        hooks::Create("construction_appear", reinterpret_cast<AppearFn>(a.construction_appear), &AppearDetour, &g_appear)
        ? "print like their builder's" : "print short (no hook)");
    LOG("[construct] the others' watchtowers %s", a.point_notify_vtable && a.mission_tell &&
        hooks::Create("mission_tell", reinterpret_cast<MissionTellFn>(a.mission_tell), &MissionTellDetour, &g_mission_tell)
        ? "count for your orders" : "do NOT count for your orders (no hook)");
    LOG("[construct] the others' new ladders %s here", a.ladder_start && hooks::Create("ladder_start", a.ladder_start,
        &LadderStartDetour, &g_ladder_start) ? "fall" : "do NOT fall (no hook): they stand until they lie at their owner's");
    LOG("[construct] the others' new ropes %s", a.field_rope_start && hooks::Create("field_rope_start", a.field_rope_start,
        &RopeStartDetour, &g_rope_start) ? "start in their hand" : "are shown once they lie (no hook)");
}

void* Missions() { return g_missions; }

namespace {
void WatchTick(unsigned long long now) {
    std::vector<Watch> due;
    {
        std::lock_guard<std::mutex> l(g_share_lock);
        for (Watch& w : g_watch) {
            if (!w.t0) w.t0 = now;
            const unsigned long long at[3] = {0, 3000, 10000};
            if (w.step < 3 && now - w.t0 >= at[w.step]) due.push_back(w), ++w.step;
        }
        std::erase_if(g_watch, [](const Watch& w) { return w.step >= 3; });
    }
    for (const Watch& w : due) {
        const char* who = w.mine ? "yours" : "made here";
        if (w.step == 1) {
            LOG("[construct] watch %s %08X (%p) dump, %llu ms after:", who, w.id, w.obj, now - w.t0);
            for (std::size_t off = 0; off < 0x340; off += 32) {
                std::uint8_t b[32] = {};
                game::ReadMemory(static_cast<const char*>(w.obj) + off, b, sizeof(b));
                char line[120];
                int len = 0;
                for (int i = 0; i < 32; ++i) len += std::snprintf(line + len, sizeof(line) - len, i % 8 ? "%02X" : " %02X", b[i]);
                LOG("[construct]   +%03zX%s", off, line);
            }
            continue;
        }
        void* by_id = EntityOf(w.id);
        LOG("[construct] watch %s %08X (%p), %llu ms after: references %d, by id %p %s; type 0x%X owner %u +0x9D %u "
            "+0x328 %08X +0xE8 %d +0xF0 %p +0x100 %p",
            who, w.id, w.obj, now - w.t0, Rd<std::int32_t>(w.obj, 8), by_id, by_id ? game::ClassName(by_id) : "-",
            Rd<std::uint32_t>(w.obj, 0x64), Rd<std::uint8_t>(w.obj, 0x68), Rd<std::uint8_t>(w.obj, 0x9D),
            Rd<std::uint32_t>(w.obj, 0x328), Rd<std::int32_t>(w.obj, 0xE8), Rd<void*>(w.obj, 0xF0), Rd<void*>(w.obj, 0x100));
    }
}

void PrintTick(void* local_entity, unsigned long long now) {
    if (game::ReadGameState().loading) return;
    bool look = false;
    {
        std::lock_guard<std::mutex> l(g_share_lock);
        if (g_prints.empty()) return;
        look = std::any_of(g_prints.begin(), g_prints.end(), [](const PrintWatch& p) { return !p.point; });
    }
    std::vector<Live> world;
    if (look) ReadWorld(&world);  // not under g_share_lock: it may take the manager's lock
    void* mgr = Manager();
    std::lock_guard<std::mutex> l(g_share_lock);
    std::erase_if(g_prints, [&](PrintWatch& p) {
        if (!p.t0) p.t0 = now;
        const char* who = p.mine ? "yours" : "made here";
        for (const Live& v : world) {
            if (p.point || !v.standing || v.s.id != p.id || v.net_owned == p.mine) continue;
            p.point = v.point;
            game::WorldTransform me{};
            const bool have = local_entity && game::GetWorldTransform(local_entity, &me);
            LOG("[print] %s %08X %s stands after %llu ms, you are %.0f m from it", who, p.id, game::ClassName(p.point),
                now - p.t0, have ? std::hypot(me.pos[0] - v.s.pos[0], me.pos[1] - v.s.pos[1], me.pos[2] - v.s.pos[2]) : -1.0);
        }
        if (p.point && Rd<std::uint32_t>(p.point, 0x70) == p.id) {
            const auto b = [&](std::size_t at) { return static_cast<int>(Rd<std::uint8_t>(p.point, at)); };
            const std::array<int, 8> s{b(0x34), b(0x3B7), b(0x3E7), b(0x3CD), b(0x3E2), Rd<std::int32_t>(p.point, 0x240),
                                       Rd<std::int32_t>(p.point, 0x2E8), Rd<std::int32_t>(mgr, 0x858)};
            if (s != p.last)
                LOG("[print] %s %08X at %llu ms: state %d, printing %d, level %d of %d, +0x3E7 %d +0x3CD %d +0x3E2 %d, "
                    "waited %d, %d step(s) queued, the printer is on %08X", who, p.id, now - p.t0, s[0], s[1], b(0x3F6), b(0x3F5),
                    s[2], s[3], s[4], s[5], s[6], static_cast<unsigned>(s[7]));
            p.last = s;
        }
        return now - p.t0 > 20000;
    });
}

void RopeTick(unsigned long long now) {
    std::vector<RopeWatch> due;
    {
        std::lock_guard<std::mutex> l(g_share_lock);
        if (g_ropes.empty()) return;
        for (RopeWatch& r : g_ropes) {
            if (!r.t0) r.t0 = r.next = now;
            if (now >= r.next) due.push_back(r), r.next += 100;
        }
    }
    std::vector<Live> world;
    if (std::any_of(due.begin(), due.end(), [](const RopeWatch& r) { return !r.rope; })) ReadWorld(&world);
    for (RopeWatch& r : due) {
        if (!r.rope)
            for (const Live& v : world)
                if (v.s.id == r.id && v.point && game::IsClass(v.point, "DSFieldRope")) r.rope = v.point;
        // +0x710: 1 held, by the entity at +0x80; 8 running (the rope then copies its point count +0x874 and flag +0x879 from it).
        const char* sim = RopeSim(r.rope);
        const std::array<std::uint32_t, 3> state{Rd<std::uint32_t>(sim, 0x710), Rd<std::uint32_t>(sim, 0x1B8), Rd<std::uint32_t>(sim, 0x1A4)};
        const bool same = state == r.state;
        r.state = state;
        if (same && now - r.t0 > 15000) continue;
        const char* holder = state[0] & 1 ? Rd<const char*>(sim, 0x80) : nullptr;
        float end[3] = {};
        if (sim) game::ReadMemory(static_cast<const char*>(r.rope) + 0x850, end, sizeof(end));
        LOG("[construct] rope %s %08X %llu ms: object length %.2f, points %d, flag %u; DSFieldRope %s points %d, flag %u, length %.2f; "
            "rope simulation %s +0x710 %08X +0x1B8 %08X +0x1A4 %08X, %d joint(s), held by %s, end as last read %.1f %.1f %.1f", r.mine ? "yours" : "made here", r.id, now - r.t0, Rd<float>(r.obj, 0x328), Rd<std::int32_t>(r.obj, 0x744),
            Rd<std::uint8_t>(r.obj, 0x749), r.rope ? "found" : "not found", Rd<std::int32_t>(r.rope, 0x874),
            Rd<std::uint8_t>(r.rope, 0x879), Rd<float>(r.rope, 0x898), sim ? "found" : "not found", state[0], state[1], state[2],
            Rd<std::int32_t>(sim, 0x198), holder ? game::ClassName(holder) : "nobody", end[0], end[1], end[2]);
    }
    std::lock_guard<std::mutex> l(g_share_lock);
    for (const RopeWatch& d : due)
        for (RopeWatch& r : g_ropes)
            if (r.obj == d.obj) r.rope = d.rope, r.state = d.state;
    std::erase_if(g_ropes, [&](const RopeWatch& r) { return r.t0 && now - r.t0 > (r.rope ? 180000u : 15000u); });
}
}  // namespace

void Tick(void* local_entity, unsigned long long now) {
    ShareTick(local_entity, now);
    WatchTick(now);
    HandRopeTick();
    LyingRopeTick(now);
    RopeTick(now);
    PrintTick(local_entity, now);
    const auto& a = game::Get();
    if (g_off || !local_entity || now < g_next_ms) return;
    g_next_ms = now + kEveryMs;
    if (!a.construction_collect || !a.construction_entity || !a.engine_free) {
        g_off = true;
        LOG("[construct] probe off: an address is missing");
        return;
    }
    if (game::ReadGameState().loading) return;
    game::WorldTransform me{};
    if (!game::GetWorldTransform(local_entity, &me)) return;
    if (!g_filters_logged) {  // what the collector's filter byte does: the count for each of 0..3, once
        g_filters_logged = true;
        int counts[4] = {-1, -1, -1, -1};
        for (int f = 0; f < 4; ++f) {
            IdArray arr;
            if (Collect(static_cast<std::uint8_t>(f), me.pos, &arr)) counts[f] = arr.count;
            Free(&arr);
        }
        LOG("[construct] probe on: structures within %.0f m by the collector's filter byte: 0: %d, 1: %d, 2: %d, 3: %d",
            kRadius, counts[0], counts[1], counts[2], counts[3]);
    }
    IdArray arr;
    if (!Collect(0, me.pos, &arr)) {
        g_off = true;
        LOG("[construct] the game's collector faulted: probe off");
        return;
    }
    const std::uint32_t n = arr.count > 0 ? std::min<std::uint32_t>(arr.count, kMaxIds) : 0;
    int added = 0;
    for (std::uint32_t i = 0; i < n; ++i) {
        const std::uint32_t id = arr.data[i];
        void* ent = EntityOf(id);
        double p[3] = {Rd<double>(ent, 0xE8), Rd<double>(ent, 0xF0), Rd<double>(ent, 0xF8)};
        auto [it, fresh] = g_seen.try_emplace(id, Seen{{p[0], p[1], p[2]}, now});
        it->second.last_ms = now;
        if (fresh) ++added, Line("new", id, ent, p, me.pos);
    }
    Free(&arr);
    int gone = 0;
    for (auto it = g_seen.begin(); it != g_seen.end();) {
        if (it->second.last_ms != now) {
            const double dx = it->second.pos[0] - me.pos[0], dy = it->second.pos[1] - me.pos[1];
            // out of range is not gone: only one that vanished well inside the radius
            if (std::sqrt(dx * dx + dy * dy) < kRadius - 50.0) ++gone, Line("gone", it->first, nullptr, it->second.pos, me.pos);
            it = g_seen.erase(it);
        } else {
            ++it;
        }
    }
    if ((added || gone) && g_lines < kMaxLines)
        LOG("[construct] %u structure(s) within %.0f m (%d new, %d gone) around %.1f %.1f %.1f", n, kRadius, added, gone,
            me.pos[0], me.pos[1], me.pos[2]);
}

}  // namespace ds2coop::constructprobe
