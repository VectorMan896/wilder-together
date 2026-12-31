#include "mod/orderlog.hpp"

#include <windows.h>
#include <intrin.h>

#include <algorithm>
#include <array>
#include <map>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "mod/edition.hpp"
#include "mod/facts.hpp"
#include "mod/feed.hpp"
#include "mod/game.hpp"
#include "mod/history.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/orders.hpp"
#include "mod/order_notices.hpp"
#include "mod/score.hpp"
#include "mod/sceneplay.hpp"
#include "mod/selfcheck.hpp"
#include "mod/qpid.hpp"
#include "mod/session.hpp"
#include "mod/sharedcargo.hpp"
#include "mod/trace.hpp"
#include "mod/visit.hpp"

namespace ds2coop::orderlog {
namespace {

template <class T>
T Rd(const void* base, std::size_t off) {
    T v{};
    if (base) game::ReadMemory(static_cast<const char*>(base) + off, &v, sizeof(v));
    return v;
}

const char* TypeName(unsigned t) {
    switch (t) {
        case 1: return "main (story)";
        case 2: return "sub (story)";
        case 3: return "standard delivery";
        case 4: return "collect";
        case 7: return "lost cargo";
        case 8: return "free";
        case 9: return "aid request";
        case 0xC: return "firing range (VR)";  // DSFiringRangeMissionResource (mission catalog, 2026-12-13)
        case 0x11: return "beat enemies";
        case 0x12: return "collect from enemies";
        case 0x13: return "break cargo";
        default: return t >= 5 && t <= 0x10 ? "online / lost" : "other";
    }
}
const char* StateName(unsigned s) {
    switch (s) {
        case 0: return "invalid";
        case 0xA: return "available";
        case 0x14: return "in progress";
        case 0x1E: return "failed";
        case 0x28: return "success";
        case 0x5A: return "missing";
        case 0x64: return "consigned";
        default: return "?";
    }
}
std::string Hex(const std::uint8_t* b, std::size_t n) {
    std::string s;
    char x[3];
    for (std::size_t i = 0; i < n; ++i) std::snprintf(x, sizeof(x), "%02X", b[i]), s += x;
    return s;
}

// ---- Mission instances: S = [[mission_system_global]+0x10]; i32 count S+0x38, Instance** S+0x40 ----

struct Inst {
    const char* p = nullptr;
    const char* res = nullptr;
    std::uint64_t handle = 0;
    std::uint16_t state = 0;
    std::uint32_t flags = 0;
    std::uint8_t uuid[16] = {};
};

bool ReadInst(const char* p, Inst* out) {
    if (!p) return false;
    out->p = p;
    out->res = Rd<const char*>(p, 0x10);
    out->handle = Rd<std::uint64_t>(p, 0x28);
    out->state = Rd<std::uint16_t>(p, 0x22);
    out->flags = Rd<std::uint32_t>(p, 0x24);
    std::memset(out->uuid, 0, 16);
    if (out->res) game::ReadMemory(out->res + 0x10, out->uuid, 16);
    return true;
}

template <class F>
void ForEachInst(F&& f) {
    const char* sys = Rd<const char*>(game::Get().mission_system_global, 0);
    const char* s = Rd<const char*>(sys, 0x10);
    const auto n = Rd<std::int32_t>(s, 0x38);
    const char* list = Rd<const char*>(s, 0x40);
    if (!list || n <= 0 || n > 20000) return;
    for (int i = 0; i < n; ++i) {
        Inst in;
        if (ReadInst(Rd<const char*>(list, static_cast<std::size_t>(i) * 8), &in) && f(in)) return;
    }
}
bool FindByHandle(std::uint64_t h, Inst* out) {
    bool found = false;
    ForEachInst([&](const Inst& in) { return (found = in.handle == h) ? (*out = in, true) : false; });
    return found;
}
bool FindByUuid(const std::uint8_t* uuid, Inst* out);
}  // namespace
// Taken: in progress (0x14), or accepted with its cargo made (flag 0x40000, set by ReservedStartMission's Do after the
// cargo maker, and by StartShared on a guest) while it still reads available. [R] the host's Main Order 3 read
// "available" 2 s and 12 s after its accept, flags 0x4 at the accept and 0x8040104 once 0x14 (test 2026-12-13);
// [I] 0x40000 is set from the accept on (the 2 s / 12 s lines now log the flags to confirm it).
// Codex (Q4, 2026-12-14): StartMission writes 0x14 (0x138A41A) and 0x40000 also marks a prepared order, which can be
// undone (0x13E4E00). So 0xA + 0x40000 counts only for an order this game accepted or started in this run (noted by
// NoteStarted) and not completed since; a prepare-then-cancel case still needs a test.
std::mutex g_taken_mu;
std::vector<std::uint64_t> g_taken;  // accepted or started here this run, not completed
bool NotedTaken(std::uint64_t h) {
    std::lock_guard<std::mutex> l(g_taken_mu);
    return std::find(g_taken.begin(), g_taken.end(), h) != g_taken.end();
}
bool IsTaken(const Inst& in) {
    return in.state == 0x14 || (in.state == 0xA && (in.flags & 0x40000) && NotedTaken(in.handle));
}
bool StoryMain(std::uint64_t handle) { return ((handle >> 32) & 0x3F) == 1; }

std::vector<net::TableRow> LostDestinations() {
    std::vector<net::TableRow> out;
    ForEachInst([&](const Inst& in) {
        if (net::LostKey(in.handle) && game::IsKindOf(in.res, ".?AVDSOfflineLostMissionResource@@")) {
            const auto id = Rd<std::uint32_t>(in.res, 0x7C);
            if (id && id != 0xffffffffu) out.push_back({in.handle, static_cast<std::int32_t>(id), 0});
        }
        return false;
    });
    return out;
}

std::vector<net::TableRow> Orders() {
    std::vector<net::TableRow> out;
    ForEachInst([&](const Inst& in) {
        if (!in.handle || (in.handle & 0x10000000)) return false;
        // Any other order may be taken again after it is done: only whether it is in progress is the same in both games.
        const std::int32_t v = (IsTaken(in) ? net::kInProgress : 0) | (StoryMain(in.handle) && (in.flags & 0x2) ? net::kDone : 0);
        if (v) out.push_back({in.handle, v, 0});
        return false;
    });
    return out;
}
bool Taken(std::uint64_t handle) {
    Inst in;
    return FindByHandle(handle, &in) && IsTaken(in);
}
bool StoryReached(std::uint64_t handle) {
    Inst in;  // [R log 2026-12-26] a finished order reads available, flags 0x8000006; one not reached yet flags 0
    return FindByHandle(handle, &in) && (in.state == 0x14 || (in.flags & 0x2));
}
namespace {
bool FindByUuid(const std::uint8_t* uuid, Inst* out) {
    static const std::uint8_t zero[16] = {};
    if (!std::memcmp(uuid, zero, 16)) return false;
    bool found = false;
    ForEachInst([&](const Inst& in) { return (found = !std::memcmp(in.uuid, uuid, 16)) ? (*out = in, true) : false; });
    return found;
}

// The resource's class name: its vtable slot 0 is GetRTTI, `lea rax,[rip+desc]; ret`; the name is at desc+0x40.
std::string ClassOf(const char* res) {
    const char* fn = Rd<const char*>(Rd<const char*>(res, 0), 0);
    std::uint8_t b[8] = {};
    if (!fn || !game::ReadMemory(fn, b, 8) || b[0] != 0x48 || b[1] != 0x8D || b[2] != 0x05 || b[7] != 0xC3) return "?";
    std::int32_t rel;
    std::memcpy(&rel, b + 3, 4);
    const char* name = Rd<const char*>(fn + 7 + rel, 0x40);
    char s[80] = "";
    if (!name || !game::ReadMemory(name, s, sizeof(s) - 1)) return "?";
    s[sizeof(s) - 1] = 0;
    return s;
}

// The order's name in the current language (a guess at LocalizedTextResource: +0x20 the text, +0x28 its u16 length;
// language-dependent: for the log only, never a key). Description: res+0xA8 for story resources, else res+0xA0.
std::string NameOf(const char* res, const std::string& cls) {
    const char* desc = Rd<const char*>(res, cls == "DSStoryMissionResource" ? 0xA8 : 0xA0);
    const char* text = Rd<const char*>(desc, 0x28);  // MissionName
    const char* chars = Rd<const char*>(text, 0x20);
    const auto len = Rd<std::uint16_t>(text, 0x28);
    char s[128] = "";
    if (!chars || len == 0 || len >= sizeof(s) || !game::ReadMemory(chars, s, len)) return "";
    s[len] = 0;
    for (char& c : s)
        if (c && static_cast<unsigned char>(c) < 0x20) return "";
    return s;
}

}  // namespace
std::uint32_t LostDestination(std::uint64_t link) {
    Inst in;
    if (!FindByHandle(link & kLinkMask, &in) || !game::IsKindOf(in.res, ".?AVDSOfflineLostMissionResource@@")) return 0;
    const auto id = Rd<std::uint32_t>(in.res, 0x7C);  // read by its own "destination" (0x1376600)
    return id == 0xFFFFFFFFu ? 0 : id;
}
OrderFacts About(std::uint64_t link) {
    const std::uint64_t handle = link & kLinkMask;
    OrderFacts f{"", TypeName(static_cast<unsigned>(handle >> 32) & 0x3F), "not in this game"};
    Inst in;
    if (FindByHandle(handle, &in)) f.name = NameOf(in.res, ClassOf(in.res)), f.state = StateName(in.state);
    return f;
}
namespace {

// A getter `lea rax,[rcx+disp32]; ret` at vtable byte offset `slot`: the field's offset, or -1.
int LeaOffset(const char* res, std::size_t slot) {
    const char* fn = Rd<const char*>(Rd<const char*>(res, 0), slot);
    std::uint8_t b[8] = {};
    if (!fn || !game::ReadMemory(fn, b, 8) || b[0] != 0x48 || b[1] != 0x8D || b[2] != 0x81 || b[7] != 0xC3) return -1;
    std::int32_t d;
    std::memcpy(&d, b + 3, 4);
    return d > 0 && d < 0x400 ? d : -1;
}

const char* CreateOption(unsigned o) {
    switch (o) {
        case 5: return "to your backpack";
        case 0x14: return "to a jellyfish";
        case 0xF: return "to a hand catcher";
        default: return "at the terminal (or placed)";
    }
}

void LogResource(const char* tag, const Inst& in) {
    const std::string cls = ClassOf(in.res);
    const std::string name = NameOf(in.res, cls);
    const unsigned type = static_cast<unsigned>(in.handle >> 32) & 0x3F;
    LOG("[orders] %s: %s %016llX (%s), %s \"%s\", resource %p uuid %s, state %s (0x%X), flags 0x%X", tag,
        TypeName(type), static_cast<unsigned long long>(in.handle),
        (in.handle & 0x10000000) ? "made in this save: per-save handle" : "from game data: the same in every save",
        cls.c_str(), name.c_str(), static_cast<const void*>(in.res), Hex(in.uuid, 16).c_str(),
        StateName(in.state), in.state, in.flags);
    // Time limits: res+0x50 {i32 count, DSMissionEventTimerResource** +0x58}: +0x20 id, +0x28 seconds, +0x53 game over.
    const auto timers = Rd<std::int32_t>(in.res, 0x50);
    const char* tl = Rd<const char*>(in.res, 0x58);
    for (int i = 0; tl && i < timers && i < 8; ++i) {
        const char* t = Rd<const char*>(tl, static_cast<std::size_t>(i) * 8);
        LOG("[orders]   timer %d: id %d, %.0f s, %s", i, Rd<std::int32_t>(t, 0x20), Rd<float>(t, 0x28),
            Rd<std::uint8_t>(t, 0x53) ? "the order fails when it runs out" : "not a fail timer");
    }
    // Its cargo list: vfunc +0x130 returns res+off: {i32 count, DSMissionBaggageResource** +8}.
    const int off = LeaOffset(in.res, 0x130);
    if (off < 0) {
        LOG("[orders]   cargo list: not read (no plain getter in this resource class)");
        return;
    }
    const auto n = Rd<std::int32_t>(in.res, static_cast<std::size_t>(off));
    const char* specs = Rd<const char*>(in.res, static_cast<std::size_t>(off) + 8);
    std::string list;
    int pieces = 0;
    for (int i = 0; specs && i < n && i < 60; ++i) {
        const char* spec = Rd<const char*>(specs, static_cast<std::size_t>(i) * 8);
        const char* item = Rd<const char*>(spec, 0x20);
        if (!item) continue;
        const auto code = Rd<std::uint32_t>(item, 0x44);
        const auto case_type = Rd<std::uint8_t>(item, 0x49);
        const auto amount = Rd<std::uint32_t>(item, 0x58);
        const auto option = Rd<std::uint8_t>(Rd<const char*>(spec, 0x40), 0xC8);
        const bool skipped = Rd<std::uint8_t>(spec, 0x50) != 0;
        char b[160];
        std::snprintf(b, sizeof(b), " [%08X case %u amount %u, piece %u, %s%s]", code, case_type, amount,
                      Rd<std::uint32_t>(spec, 0x30), case_type == 0xB ? "a vehicle reward" : CreateOption(option),
                      skipped ? ", not made" : "");
        if (list.size() < 1500) list += b;
        if (!skipped && case_type != 0xB) ++pieces;
    }
    LOG("[orders]   cargo list: %d entr%s, %d piece(s):%s", n, n == 1 ? "y" : "ies", pieces, list.c_str());
}

// The pieces of its cargo list made at a terminal (not given straight to the backpack, as "Return Home" does).
int TerminalPieces(const char* res) {
    const int off = LeaOffset(res, 0x130);
    if (off < 0) return 0;
    const auto n = Rd<std::int32_t>(res, static_cast<std::size_t>(off));
    const char* specs = Rd<const char*>(res, static_cast<std::size_t>(off) + 8);
    int pieces = 0;
    for (int i = 0; specs && i < n && i < 60; ++i) {
        const char* spec = Rd<const char*>(specs, static_cast<std::size_t>(i) * 8);
        const char* item = Rd<const char*>(spec, 0x20);
        pieces += item && Rd<std::uint8_t>(item, 0x49) != 0xB && Rd<std::uint8_t>(spec, 0x50) == 0 &&
                  Rd<std::uint8_t>(Rd<const char*>(spec, 0x40), 0xC8) != 5;
    }
    return pieces;
}
// How many cargo records of it this game has, or -1 if they cannot be read.
int RecordCount(std::uint64_t handle) {
    const char* mgr = Rd<const char*>(game::Get().baggage_manager, 0);
    const auto n = Rd<std::int32_t>(mgr, 0x80);
    const char* list = Rd<const char*>(mgr, 0x88);
    if (!mgr || !list || n < 0 || n > 50000) return -1;
    int found = 0;
    for (int i = 0; i < n; ++i) {
        const char* b = Rd<const char*>(list, static_cast<std::size_t>(i) * 8);
        const auto st = Rd<std::uint8_t>(b, 0x83);
        found += b && st != 0 && st != 3 && (Rd<std::uint64_t>(b, 0x28) & kLinkMask) == handle;
    }
    return found;
}

// The mission's cargo records now (baggage manager: i32 +0x80 count, Baggage** +0x88; B+0x28 the link).
void LogRecords(std::uint64_t handle, const char* when) {
    const char* mgr = Rd<const char*>(game::Get().baggage_manager, 0);
    const auto n = Rd<std::int32_t>(mgr, 0x80);
    const char* list = Rd<const char*>(mgr, 0x88);
    const char* root = Rd<const char*>(mgr, 0x24288);  // the local player's node
    if (!mgr || !list || n < 0 || n > 50000) return;
    int found = 0, backpack = 0, shelf = 0, ground = 0, other = 0;
    std::string detail;
    for (int i = 0; i < n; ++i) {
        const char* b = Rd<const char*>(list, static_cast<std::size_t>(i) * 8);
        const auto st = Rd<std::uint8_t>(b, 0x83);
        if (!b || st == 0 || st == 3) continue;
        const auto link = Rd<std::uint64_t>(b, 0x28);
        if ((link & kLinkMask) != handle) continue;
        ++found;
        const char* slot = Rd<const char*>(b, 0x98);
        const auto stype = slot ? Rd<std::uint8_t>(slot, 0) : 0;
        const char* node = Rd<const char*>(slot, 8);
        const char* where;
        if (!slot && st == 1) where = "on the ground", ++ground;
        else if (node == root && stype == 1) where = "your backpack", ++backpack;
        else if (stype == 0x26) where = "terminal shelf (to collect)", ++shelf;
        else if (stype == 0x3C) where = "mission warehouse", ++other;
        else if (stype == 0x1B) where = "a private box", ++other;
        else if (stype == 0x33) where = "delivered shelf", ++other;
        else where = "elsewhere", ++other;
        char x[120];
        std::snprintf(x, sizeof(x), " [piece %llu %08X: %s (slot type %u)]",
                      static_cast<unsigned long long>((link >> 52) & 0x1FF), Rd<std::uint32_t>(Rd<const char*>(b, 0x38), 0x44),
                      where, stype);
        if (detail.size() < 1500) detail += x;
    }
    LOG("[orders]   %s: %d cargo record(s) (backpack %d, terminal shelf %d, ground %d, other %d), %d still being made:%s",
        when, found, backpack, shelf, ground, other, Rd<std::int32_t>(mgr, 0x12168), detail.c_str());
}

// Running timers of the mission: M = [event_timer_global]: i32 M+8, Timer** M+0x10; timer +0x28 handle, +0x38 double.
void LogTimers(std::uint64_t handle) {
    const char* m = Rd<const char*>(game::Get().event_timer_global, 0);
    const auto n = Rd<std::int32_t>(m, 8);
    const char* list = Rd<const char*>(m, 0x10);
    for (int i = 0; list && i < n && i < 256; ++i) {
        const char* t = Rd<const char*>(list, static_cast<std::size_t>(i) * 8);
        if (t && Rd<std::uint64_t>(t, 0x28) == handle)
            LOG("[orders]   running timer id %u: %.1f s", Rd<std::uint32_t>(t, 0x1C), Rd<double>(t, 0x38));
    }
}

// ---- Porter levels: the DSPlayRecordManager's XOR-coded records (docs/re/orders-logger.md) ----

bool KeyOf(const char* d, const void* table, int i, std::uint32_t* e) {
    const auto t = Rd<std::uint32_t>(table, static_cast<std::size_t>(i) * 8);
    const unsigned a = t & 7, c = ((t >> 3) & 7) + 8;
    *e = Rd<std::uint32_t>(d, a * 4) ^ Rd<std::uint32_t>(d, c * 4);
    return table != nullptr;
}
bool Rec32(int i, std::uint32_t* out) {
    const char* d = Rd<const char*>(Rd<const char*>(game::Get().play_record_global, 0), 0x18);
    std::uint32_t e;
    if (!d || !KeyOf(d, game::Get().play_record_key32, i, &e)) return false;
    *out = Rd<std::uint32_t>(d, 0x40 + static_cast<std::size_t>(i) * 4) ^ e;
    return true;
}
bool Rec64(int i, std::uint64_t* out) {
    const char* d = Rd<const char*>(Rd<const char*>(game::Get().play_record_global, 0), 0x18);
    std::uint32_t e;
    if (!d || !KeyOf(d, game::Get().play_record_key64, i, &e)) return false;
    const std::uint64_t key = ((((e & 1) ? 0x90200001ull : 0ull) * 2 ^ (e & ~1ull)) << 31) | e;
    *out = Rd<std::uint64_t>(d, 0x228 + static_cast<std::size_t>(i) * 8) ^ key;
    return true;
}

void LogGrades(const char* when) {
    static const char* const kCat[5] = {"delivery", "battle", "stealth", "service", "bridge link"};
    std::string s;
    bool ok = true;
    for (int c = 0; c < 5; ++c) {
        std::uint32_t level = 0, rank = 0;
        std::uint64_t likes = 0;
        ok = Rec32(c, &level) && Rec32(5 + c, &rank) && Rec64(c, &likes) && ok;
        char b[96];
        std::snprintf(b, sizeof(b), "%s%s level %u rank %u likes %llu", c ? ", " : "", kCat[c], level, rank,
                      static_cast<unsigned long long>(likes));
        s += b;
    }
    if (!ok) {
        LOG("[orders] porter levels (%s): not readable (an address is missing)", when);
        return;
    }
    LOG("[orders] porter levels (%s): %s", when, s.c_str());
}

// ---- Hooks (call-through) ----

using CompleteFn = std::uint64_t(__fastcall*)(void*, void*, void*, void*);
CompleteFn g_complete = nullptr;
using LikesFn = std::uint64_t(__fastcall*)(void*, void*, void*, void*);
LikesFn g_likes = nullptr;

struct Pending {
    std::uint64_t handle = 0, at = 0;
    int step = 0;  // 0: due at +2 s, 1: due at +12 s
};
std::mutex g_mutex;
std::vector<Pending> g_pending;
RecentStarts g_recent;
std::uint64_t g_grades_due = 0;
std::atomic<unsigned> g_logged{0};

std::atomic<std::uint64_t> g_story_done_ms{0};  // when a story order was last finished here

// ---- The host's story on a guest (#99): orders the host finished or started, kept until they can be done here ----
// And on the host, a story order a guest finished (the owner, 2026-12-24 02:01: player 3 handed in "Deliver the Chiral
// Network Gateway to C1", it stayed open and untaken on the host, whose terminal and room then stayed locked for the
// others): if the host's own is in progress it is finished as below, or the host is told to finish it; one not in
// progress is left alone (starting it broke a scene, 02:22:45). The host's finish goes to the other guests as its own.
struct HostStory {
    std::uint64_t handle = 0, seen = 0;
    bool told = false;
    std::uint64_t left = 0, said = 0;  // since when it is left open after a script's finish there, and when that was last logged
    bool terminal = false;
    unsigned attempts = 0;
};
std::vector<HostStory> g_host_done, g_host_next;  // game thread
std::uint64_t g_started_by_mod = 0;                // the last story order FollowHostStory started here. Game thread
std::atomic<std::uint64_t> g_first_done_ms{0};     // when "Return Home" was finished here with a partner, until CheckTutorial

void Keep(std::vector<HostStory>* list, std::uint64_t handle, std::uint64_t now, bool terminal = false) {
    for (HostStory& h : *list)
        if (h.handle == handle) {
            h.terminal |= terminal;
            return;
        }
    if (list->size() < 32) {
        list->push_back({handle, now});
        list->back().terminal = terminal;
    }
}

// ---- A story order's finish, shared (#99) ----
using EventFn = std::uint64_t(__fastcall*)(const char*, const char*, std::uint32_t);
EventFn g_event = nullptr;
// Of none that was left open is the trace lost without a word.
void ForgetHostStory(const char* why) {
    for (const HostStory& h : g_host_done)
        if (h.left) LOG("[orders] %016llX was left open here and is not followed any more: %s", static_cast<unsigned long long>(h.handle), why);
    g_host_done.clear(), g_host_next.clear();
}
struct Asked {
    std::uint64_t handle = 0;
    int player = 0;
    bool answered = false, go = false;
    bool terminal = false;  // handed in at a terminal: see kAtTerminal
    bool script = false;    // a script of the game finished it there: see LeavesOpen
    bool near_by = false;   // to that player, at the "go"
    std::uint64_t since = 0, said = 0;  // when it was asked, and when this player was last told to come
    std::uint64_t went = 0;             // when the "go" was first seen
};
std::mutex g_finished_mu;
RecentFinishes g_finished;
std::vector<Asked> g_asked;                       // game thread
struct Held {                                     // a finish asked for here that waits for the others: see HoldsFinish
    std::uint64_t handle = 0, since = 0, said = 0, asked = 0;  // handle 0: none
    unsigned ready = 0, away = 0;                 // a bit per player; away: does not have the order, nobody to wait for
};
std::mutex g_held_mu;
Held g_held;
std::atomic<std::uint64_t> g_together_ms{0};       // when it was finished with a partner, until its scene was checked

// 0x13E4380's last argument for a hand-in at a terminal. Its cutscene is the terminal's own, only for who stands there
// (docs/re/party-vote.md, 2026-12-23). A "go" carries it in `state` (`event` is the session's own counter).
constexpr std::uint32_t kAtTerminal = 1;

// The cutscene of another player's hand-in, until it is joined here or dropped. Game thread.
struct Joining {
    std::uint64_t handle = 0, since = 0;  // handle 0: none
    sceneplay::Key network{};
    int player = 0, node = 0;
    double metres = -1;  // from that player when it started
} g_joining;
std::vector<Joining> g_connects;  // the same hand-ins, joined or not, until the areas they connected are connected here
std::mutex g_scene_mu;  // the rest: NoteCutscene, any thread
struct HandIn {  // a story order handed in here at a terminal
    std::uint64_t handle = 0, since = 0, said = 0;  // handle 0: none
    std::uint64_t asked = 0;                        // when the others were last asked
    std::vector<std::uint64_t> more;                // handed in while it waits: the others finish them with it
    unsigned ready = 0, away = 0;                   // a bit per player; away: does not have the order, nobody to wait for
    bool scene = false;                             // its cutscene is next and waits
} g_hand_in;
std::atomic<bool> g_waits{false};                   // g_hand_in is set
std::uint64_t g_handed_in = 0, g_handed_in_ms = 0;  // the last one let go on, until its cutscene starts
sceneplay::Key g_scene_here{};                      // the last cutscene's network here, and when
std::uint64_t g_scene_here_ms = 0;
std::atomic<std::uint64_t> g_terminal_ms{0};         // when this player last began to use a terminal

void Tell(std::uint8_t what, std::uint64_t handle, std::uint32_t arg = 0) {
    net::OrderNotice n;
    n.what = what, n.handle = handle, n.state = static_cast<std::uint16_t>(arg);
    session::QueueOrderNotice(n);
}

// Where in fullgame.dll, the game's compiled scripts, a caller is; 0: elsewhere. The script's native (0x13AC160) jumps to the queue, so the
// return address is the script's own.
std::uint64_t ScriptAt(const void* caller) {
    HMODULE in = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCWSTR>(caller), &in);
    return in && in == GetModuleHandleW(L"fullgame.dll") ? reinterpret_cast<std::uintptr_t>(caller) - reinterpret_cast<std::uintptr_t>(in) : 0;
}

// kSharedStory: each player finishes "Return Home" and watches its scenes alone (the owner, 2026-12-29, after two runs in which a finish made
// together lost one player's scene, public #66). The other's stays open for their own script (LeavesOpen).
bool Holds(std::uint64_t handle, bool terminal) { return !kSharedStory && HoldsFinish(handle, terminal); }

// The order event queue (0x13E4380: list, order, int), any thread: an order asked to finish.
std::uint64_t __fastcall EventDetour(const char* list, const char* order, std::uint32_t arg) {
    static const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    const auto handle = Rd<std::uint64_t>(order, 0x28);
    const auto state = Rd<std::uint16_t>(order, 0x22);
    const auto now = GetTickCount64();
    // Not held, but for HoldsFinish: the script or page that asks goes on at once, as if it were done. A held boss order crashed the game on its
    // result page (DS2.exe+0x180B0AA, 2026-12-27 13:58 and 14:10).
    const bool shares = order && SharesFinish(handle, state) && session::PartnerConnected();
    const std::uint64_t script = ScriptAt(_ReturnAddress());
    static std::atomic<int> s_logged{0};
    const bool log = s_logged.fetch_add(1) < 400;
    if (log && script)
        LOG("[orders] a script finishes %016llX: fullgame.dll+0x%llX", static_cast<unsigned long long>(handle), static_cast<unsigned long long>(script));
    if (shares && Holds(handle, arg == kAtTerminal)) {
        std::lock_guard<std::mutex> l(g_held_mu);
        if (!g_held.handle) {
            g_held = {handle, now, 0, now};
            Tell(net::kOrderAsk, handle);
            LOG("[orders] finish asked for: %016llX; held until the others are near and free", static_cast<unsigned long long>(handle));
        }
        return 1;  // queued
    }
    if (shares && arg == kAtTerminal) {
        // The page chooses what follows it 0.17 s later, and that may ask whether the order is done. The cutscene
        // waits instead (HoldScene), and the others' finish with it.
        std::lock_guard<std::mutex> l(g_scene_mu);
        if (!g_hand_in.handle) {
            g_hand_in = {}, g_hand_in.handle = handle, g_hand_in.since = g_hand_in.asked = now, g_waits = true;
            Tell(net::kOrderAsk, handle, kAtTerminal);
        } else if (auto& more = g_hand_in.more; handle != g_hand_in.handle && std::find(more.begin(), more.end(), handle) == more.end()) {
            more.push_back(handle);
        }
    } else if (shares && !InBossFight(game::ReadGameState().lo)) {  // a boss order: everyone's own fight ends it
        Tell(net::kOrderGo, handle, script ? kByScript : 0);
    }
    if (log)
        LOG("[orders] finish asked for: %016llX, state %X, arg %u, from DS2.exe+0x%llX", static_cast<unsigned long long>(handle),
            state, arg, static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - base));
    return g_event(list, order, arg);
}

// The game's own way to finish one, as a hand-in and its scripts do (0x13E4380: queued, done on its next update).
bool RequestFinish(const char* inst, std::uint32_t arg = 0) {
    const char* s = Rd<const char*>(Rd<const char*>(game::Get().mission_system_global, 0), 0x10);
    if (!g_event || !s) return false;
    __try {
        g_event(s + 0x210, inst, arg);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}  // namespace
double MetresFrom(int player) {
    game::WorldTransform me;
    void* entity = game::LocalPlayerEntity();
    const session::PartyPeer peer = session::ReadParty(player);
    const net::Pose& there = peer.pose;
    if (!peer.pose_ms || GetTickCount64() > peer.pose_ms + 2000) return -1;  // not heard from
    if (there.flags & net::Pose::kElsewhere) return 1e7;  // on another continent: too far for anything
    if (!entity || !game::GetWorldTransform(entity, &me) || !(there.flags & net::Pose::kHasEntity)) return -1;
    return std::hypot(me.pos[0] - there.pos[0], me.pos[1] - there.pos[1], me.pos[2] - there.pos[2]);
}
namespace {

// The grading page after the scene shows the orders on this list; a hand-in at a terminal puts its own there.
bool AddGraded(std::uint64_t handle) {
    void* fn = game::Get().order_graded;
    if (!fn) return false;
    __try {
        reinterpret_cast<void(__fastcall*)(void*, std::uint64_t)>(fn)(nullptr, handle);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void NoteScene(int player, const net::OrderNotice& n) {
    history::Note(player, "delivered", history::Order(n.handle));
    Joining j{n.handle, GetTickCount64(), {}, player, n.state, MetresFrom(player)};
    std::memcpy(j.network.data(), n.uuid, 16);
    const bool near_by = JoinsScene(j.metres);
    if (g_connects.size() < 16) g_connects.push_back(j);
    LOG("[scene] player %d's cutscene of order %016llX: network %s, node %d, %.0f m from you%s", player + 1,
        static_cast<unsigned long long>(n.handle), sceneplay::Hex(j.network).c_str(), j.node, j.metres,
        near_by ? "" : ": too far to join");
    if (near_by) g_joining = j;
    else feed::Post("You are too far from %s to join the cutscene", session::DisplayName(player).c_str());
}

bool FinishedHere(const Joining& j, const Inst& in, std::uint64_t now) {
    std::lock_guard<std::mutex> l(g_finished_mu);
    return in.state == 0x28 || (in.state != 0x14 && g_finished.Has(j.handle, now));
}

// The areas another player's hand-in connected: before its cutscene is joined, as in their game, and also when it is not joined.
void ConnectAreas(std::uint64_t now, std::uint64_t free_ms) {
    std::erase_if(g_connects, [&](const Joining& j) {
        Inst in;
        if (Age(now, j.since) > 60000 || !FindByHandle(j.handle, &in)) return true;
        net::SceneSteps steps;
        if (free_ms < 500 || !FinishedHere(j, in, now) || !session::TakeSceneSteps(j.player, j.handle, &steps)) return false;
        qpid::Connect(steps.areas, j.player);
        return true;
    });
}

// Joins once this game has finished the order too (its result is on the grading page) and the player is free.
void JoinScene(std::uint64_t now, std::uint64_t free_ms) {
    if (!g_joining.handle) return;
    const Joining j = g_joining;
    const auto drop = [&](const char* why) {
        LOG("[scene] player %d's cutscene is not joined: %s", j.player + 1, why);
        g_joining = {};
    };
    bool here;
    {
        std::lock_guard<std::mutex> l(g_scene_mu);
        here = g_scene_here_ms && g_scene_here == j.network && Age(now, g_scene_here_ms) < 30000;
    }
    if (here) return drop("it plays here already");
    if (Age(now, j.since) > 25000) return drop("this game was not ready within 25 s");
    Inst in;
    if (!FindByHandle(j.handle, &in)) return drop("the order is not in this game");
    if (!FinishedHere(j, in, now) || free_ms < 500) return;
    net::SceneSteps steps;
    if (!session::TakeSceneSteps(j.player, j.handle, &steps)) {
        if (Age(now, j.since) < 4000) return;  // sent three times, a second apart
        LOG("[scene] what player %d's cutscene goes on to did not come: only the cutscene is joined", j.player + 1);
    }
    steps.facts = facts::NotSetHere(std::move(steps.facts));
    if (!qpid::AnyConnected(steps.areas)) steps.areas.clear();  // else the scene shows their connection
    if (!AddGraded(j.handle)) return drop("the order could not be put on the grading page");
    LOG("[scene] joining player %d's cutscene, %llu ms after it started there; %zu network(s) wait for its end there, %zu facts",
        j.player + 1, static_cast<unsigned long long>(Age(now, j.since)), steps.callers.size(), steps.facts.size());
    feed::Post("Joining %s's cutscene", session::DisplayName(j.player).c_str());
    sceneplay::RequestJoin(j.network, j.node, steps);
    g_joining = {};
}

// An order handed in here: when its cutscene starts and the others finish theirs.
void ShareHandIn(std::uint64_t now, bool world) {
    HandIn h;
    {
        std::lock_guard<std::mutex> l(g_scene_mu);
        h = g_hand_in;
    }
    if (!h.handle) return;
    unsigned others = 0, there = h.away;
    std::string names;
    for (int i = 0; i < 4 && session::PartnerConnected(); ++i) {
        if (i == session::MyPlayer() || !session::PlayerConnected(i)) continue;
        others |= 1u << i;
        if ((h.ready >> i & 1) && JoinsScene(MetresFrom(i))) there |= 1u << i;
        if (!(there >> i & 1)) names += (names.empty() ? "" : ", ") + session::DisplayName(i);
    }
    const std::uint64_t ms = Age(now, h.since);
    if (world && !MayStartScene(others, there, h.ready, h.scene, ms)) {
        if (AsksAgain(others, h.ready, Age(now, h.asked))) {
            Tell(net::kOrderAsk, h.handle, kAtTerminal);
            std::lock_guard<std::mutex> l(g_scene_mu);
            g_hand_in.asked = now;
        }
        if (h.scene && ms >= 700 && now - h.said >= 7000) {
            feed::Post("Cutscene: waiting for %s to come here", names.c_str());
            std::lock_guard<std::mutex> l(g_scene_mu);
            g_hand_in.said = now;
        }
        return;
    }
    {
        std::lock_guard<std::mutex> l(g_scene_mu);
        h.more = std::move(g_hand_in.more);
        g_hand_in = {}, g_waits = false;
        g_handed_in = h.handle, g_handed_in_ms = now;
    }
    Tell(net::kOrderGo, h.handle, kAtTerminal);
    for (const std::uint64_t handle : h.more) Tell(net::kOrderGo, handle, kAtTerminal);
    LOG("[scene] the hand-in %016llX goes on after %llu ms, %s%s%s", static_cast<unsigned long long>(h.handle),
        static_cast<unsigned long long>(ms), h.scene ? "its cutscene starts " : "no cutscene waits",
        !h.scene ? "" : names.empty() ? "together" : "without ", h.scene ? names.c_str() : "");
    if (!h.more.empty()) LOG("[scene] %zu more order(s) handed in meanwhile: the others finish them too", h.more.size());
}

// The held finish: let go once all are near and free, or after 20 s.
void ShareHeld(std::uint64_t now, bool world) {
    Held h;
    {
        std::lock_guard<std::mutex> l(g_held_mu);
        h = g_held;
    }
    if (!h.handle) return;
    const auto let_go = [] {
        std::lock_guard<std::mutex> l(g_held_mu);
        g_held = {};
    };
    Inst in;
    if (!world || !FindByHandle(h.handle, &in) || in.state != 0x14) {
        LOG("[orders] the held finish of %016llX is dropped: %s", static_cast<unsigned long long>(h.handle), world ? "the order is not in progress any more" : "loading");
        return let_go();
    }
    unsigned others = 0, there = h.away;
    std::string names;
    for (int i = 0; i < 4 && session::PartnerConnected(); ++i) {
        if (i == session::MyPlayer() || !session::PlayerConnected(i)) continue;
        others |= 1u << i;
        if ((h.ready >> i & 1) && JoinsScene(MetresFrom(i))) there |= 1u << i;
        if (!(there >> i & 1)) names += (names.empty() ? "" : ", ") + session::DisplayName(i);
    }
    const std::uint64_t ms = Age(now, h.since);
    if (!MayFinish(others, there, ms)) {
        const bool ask = AsksAgain(others, h.ready, Age(now, h.asked)), say = ms >= 700 && now - h.said >= 7000;
        if (ask) Tell(net::kOrderAsk, h.handle);
        if (say) feed::Post("Cutscene: waiting for %s to come here", names.c_str());
        std::lock_guard<std::mutex> l(g_held_mu);
        if (ask) g_held.asked = now;
        if (say) g_held.said = now;
        return;
    }
    let_go();
    std::erase_if(g_asked, [&](const Asked& a) { return a.handle == h.handle; });
    const bool ok = RequestFinish(in.p);
    if (ok) Tell(net::kOrderGo, h.handle);
    if (ok && others) g_together_ms = now;
    LOG("[orders] %016llX %s after %llu ms, %s%s", static_cast<unsigned long long>(h.handle), ok ? "finished" : "could NOT be finished",
        static_cast<unsigned long long>(ms), names.empty() ? "together" : "without ", names.c_str());
}

// Finished with a partner connected: the scene it starts has to play here, and still 10 s later (it was dropped 15 ms after its start,
// public #66).
void CheckTogether(std::uint64_t now) {
    if (!g_together_ms || Age(now, g_together_ms) < 10000) return;
    bool played;
    {
        std::lock_guard<std::mutex> l(g_scene_mu);
        played = g_scene_here_ms + 1000 >= g_together_ms;
    }
    const bool on = game::ReadGameState().cutscene;
    selfcheck::Auto("first-scene", played && on, "10 s after the finish with a partner connected: a cutscene %s here, and %s",
                    played ? "started" : "did NOT start", on ? "one is on" : "NONE is on (or all voted to skip it)");
    g_together_ms = 0;
}

// The steps of the story's own mission. The game puts them on and off with a list of {step's resource, mission instance} (0x13BE130): a mission
// instance +0x18 has its steps, +0x18 / +0x20 all of them and +0x28 / +0x30 those that run; a step +0x10 its resource, there +0x10 its GUID and
// +0x28 its number.
struct StepEntry {
    const char* res = nullptr;
    const char* inst = nullptr;
    std::uint32_t unused = 0;
    std::uint8_t on = 0, done = 1, pad[2] = {};
};
static_assert(sizeof(StepEntry) == 0x18);
struct StepList {
    StepEntry* p = nullptr;
    std::int32_t n = 0, room = 0;
};
using StepsFn = void(__fastcall*)(void* queue, StepList* list, std::uint32_t later);
StepsFn g_put_steps = nullptr;
std::mutex g_step_mu;
std::uint64_t g_took = 0, g_took_ms = 0;  // the story order this player took at a terminal last. Under g_step_mu
struct TheirStep {  // the step another player's story was put on, until yours is too
    int player = -1;
    net::OrderNotice n;
    std::uint64_t since = 0;
};
TheirStep g_their_step;          // game thread
TheirStep g_own_step;            // the step your own order put your story on, to end what the others end. Under g_step_mu
std::atomic<std::int64_t> g_step_run{0};  // the step begun here for another player, until its room comes

std::int64_t StepNumber(const char* res) { return Rd<std::int32_t>(res, 0x28); }

void __fastcall StepsDetour(void* queue, StepList* list, std::uint32_t later) {
    std::vector<StepEntry> begun;
    if (!later && list)
        for (std::int32_t i = 0, n = Rd<std::int32_t>(list, 8); i < n && i < 64; ++i)
            if (StepEntry e; game::ReadMemory(Rd<const char*>(list, 0) + i * sizeof(e), &e, sizeof(e)) && e.on && e.res && e.inst) begun.push_back(e);
    g_put_steps(queue, list, later);
    for (const StepEntry& e : begun) {
        const std::int64_t step = StepNumber(e.res);
        if (const std::int64_t ran = g_step_run.load(); ran && step >= 10000000 && MainStep(step) == ran) {
            g_step_run.store(0);
            selfcheck::Auto("room-both", true, "the part %lld of the step begun here for another player began: the room after the delivery", static_cast<long long>(step));
        }
        net::OrderNotice n;
        n.handle = Rd<std::uint64_t>(e.inst, 0x28);
        if (((n.handle >> 32) & 0x3F) != 8 || step < 10000 || step > 65535) continue;
        std::lock_guard<std::mutex> l(g_step_mu);
        if (!g_took || GetTickCount64() - g_took_ms > 120000) continue;
        if (!StepOfOrder(step, g_took)) {
            LOG("[orders] the story's step %lld began within 2 min of your order %016llX: not known to belong to it, not shared",
                static_cast<long long>(step), static_cast<unsigned long long>(g_took));
            continue;
        }
        n.what = net::kOrderStep, n.state = static_cast<std::uint16_t>(step);
        game::ReadMemory(e.res + 0x10, n.uuid, 16);
        session::QueueOrderNotice(n);
        g_own_step = {session::MyPlayer(), n, GetTickCount64()};
        LOG("[orders] your order %016llX put the story on step %lld: the others are told", static_cast<unsigned long long>(g_took), static_cast<long long>(step));
        g_took = 0;
    }
}

bool PutSteps(StepList* list) {
    __try {
        g_put_steps(nullptr, list, 0);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::vector<const char*> StepsIn(const char* set, std::size_t at) {
    std::vector<const char*> out;
    const auto n = Rd<std::int32_t>(set, at);
    const char* list = Rd<const char*>(set, at + 8);
    for (std::int32_t i = 0; list && i < n && i < 4096; ++i)
        if (const char* res = Rd<const char*>(Rd<const char*>(list, std::size_t(i) * 8), 0x10)) out.push_back(res);
    return out;
}

// The delivery's private room is still to come here: the story is on an order's step and no part of it runs (the room is its first part).
// Another order would end that step.
bool RoomToCome() {
    bool to_come = false;
    ForEachInst([&](const Inst& in) {
        if (((in.handle >> 32) & 0x3F) != 8) return false;
        const auto running = StepsIn(Rd<const char*>(in.p, 0x18), 0x28);
        for (const char* res : running)
            if (const std::int64_t step = StepNumber(res); step >= 10000 && step <= 65535 && StepOfOrder(step, 0x10100000000ull | (step % 1000)))
                to_come |= std::none_of(running.begin(), running.end(), [&](const char* o) { return StepNumber(o) != step && MainStep(StepNumber(o)) == step; });
        return false;
    });
    return to_come;
}

// Yours goes on the step too, once you are free: the game ends and begins them as it does for the player who took the order. The taker's
// game leaves older steps running (10020 at 10050); ended for the others only, the room after the order had another scene in each game
// (2026-12-30 21:48:36). So they end in the taker's game too.
void FollowStep(std::uint64_t now, std::uint64_t free_ms) {
    TheirStep& t = g_their_step;
    if (std::lock_guard<std::mutex> l(g_step_mu); t.player < 0 && g_own_step.player >= 0) {
        if (session::PartnerConnected()) t = g_own_step;
        g_own_step = {};
    }
    if (t.player < 0 || !g_put_steps) return;
    const auto drop = [&](const char* why) {
        LOG("[orders] the story's step %u of player %d: %s", t.n.state, t.player + 1, why);
        t = {};
    };
    if (now - t.since > 600000) return drop("not begun here in 10 min, given up");
    for (const HostStory& h : g_host_next)  // the order first, as in the taker's game (2026-12-30 21:02:08: the step came to a game without it)
        if (StepOfOrder(t.n.state, h.handle)) return void(t.since = now);
    if (free_ms < 3000 || sceneplay::Playing() || InBossFight(game::ReadGameState().lo)) return;
    Inst in;
    if (!FindByHandle(t.n.handle, &in)) return drop("its mission is not in this game");
    const char* set = Rd<const char*>(in.p, 0x18);
    const auto running = StepsIn(set, 0x28);
    std::vector<StepEntry> entries;
    bool runs = false;
    for (const char* res : running) {
        const std::int64_t step = StepNumber(res);
        runs |= step == t.n.state;
        if (IsPast(step, t.n.state)) return drop("this game is further on");
        if (EndsBefore(step, t.n.state)) entries.push_back({res, in.p});
    }
    std::sort(entries.begin(), entries.end(), [](const StepEntry& a, const StepEntry& b) { return StepNumber(a.res) > StepNumber(b.res); });  // parts first
    const std::size_t ends = entries.size();
    if (runs && !ends) return drop("runs here already");
    if (!runs) for (const char* res : StepsIn(set, 0x18)) {
        std::uint8_t id[16] = {};
        if (StepNumber(res) == t.n.state && game::ReadMemory(res + 0x10, id, 16) && !std::memcmp(id, t.n.uuid, 16)) entries.push_back({res, in.p, 0, 1});
    }
    if (!runs && entries.size() != ends + 1) return drop("not found in this game");
    StepList list{entries.data(), static_cast<std::int32_t>(entries.size()), static_cast<std::int32_t>(entries.size())};
    const bool called = PutSteps(&list);
    bool on = false;
    for (const char* res : StepsIn(set, 0x28)) on |= StepNumber(res) == t.n.state;
    selfcheck::Auto("story-step", called && on, "player %d's order put the story on step %u: %s here too, %zu earlier one(s) ended", t.player + 1, t.n.state,
                    called ? on ? "it runs" : "it does NOT run" : "the game faulted, it does NOT run", ends);
    if (on && !runs) g_step_run.store(t.n.state);
    t = {};
}

void NoteSharedFinish(int player, const net::OrderNotice& n) {
    if (n.what == net::kOrderScene) return NoteScene(player, n);
    if (n.what == net::kOrderStep) {
        LOG("[orders] player %d's story is on step %u: yours goes there too", player + 1, n.state);
        g_their_step = {player, n, GetTickCount64()};
        return;
    }
    if (n.what == net::kOrderReady) {
        std::lock_guard<std::mutex> l(g_scene_mu);
        if (g_hand_in.handle == n.handle) {
            g_hand_in.ready |= 1u << player;
            if (n.state) g_hand_in.away |= 1u << player;
        }
        std::lock_guard<std::mutex> h(g_held_mu);
        if (g_held.handle == n.handle) {
            g_held.ready |= 1u << player;
            if (n.state) g_held.away |= 1u << player;
        }
        return;
    }
    const bool go = n.what == net::kOrderGo, terminal = n.state == kAtTerminal, script = go && n.state == kByScript;
    const bool near_by = go && Holds(n.handle, terminal) && JoinsScene(MetresFrom(player));
    for (Asked& a : g_asked)
        if (a.handle == n.handle) {
            if (n.what == net::kOrderAsk) a.answered = false;  // asked again: the answer was lost
            return void((a.go |= go, a.terminal |= terminal, a.near_by |= near_by, a.script |= script));
        }
    if (g_asked.size() < 16) g_asked.push_back({n.handle, player, false, go, terminal, script, near_by, GetTickCount64()});
}

// A script finished it there and none did here: this game's own goes on, and FollowHostStory looks after it.
void LeaveOpen(const Asked& a, std::uint64_t now) {
    LOG("[orders] a script finished %016llX for player %d, none did here so far: yours stays open", static_cast<unsigned long long>(a.handle), a.player + 1);
    Keep(&g_host_done, a.handle, now);
    for (HostStory& h : g_host_done)
        if (h.handle == a.handle && !h.left) h.left = h.said = now;
}

// Every frame, also in scenes and menus. `free_ms`: how long this player has been free of them, 0 while not.
void ShareFinishes(std::uint64_t now, std::uint64_t free_ms, bool world) {
    const bool together = session::PartnerConnected();
    ShareHandIn(now, world);
    ShareHeld(now, world);
    CheckTogether(now);
    if (!together || !world) {
        if constexpr (kSharedStory)
            for (const Asked& a : g_asked)
                if (together && a.go && a.script) LeaveOpen(a, now);  // a loading screen within its 20 s
        return void((g_asked.clear(), g_connects.clear(), g_joining = {}));
    }
    ConnectAreas(now, free_ms);
    JoinScene(now, free_ms);
    const bool boss = InBossFight(game::ReadGameState().lo);
    std::erase_if(g_asked, [&](Asked& a) {
        Inst in;
        if (!FindByHandle(a.handle, &in) || in.state != 0x14) {  // not the same story here: nobody waits for this player
            if (!a.answered) Tell(net::kOrderReady, a.handle, 1);
            return true;
        }
        // A hand-in without a cutscene goes on within 2 s: nobody is called for one.
        if (a.terminal && !a.go && Age(now, a.since) >= 3000 && now - a.said >= 20000) {
            const double metres = MetresFrom(a.player);
            if (!JoinsScene(metres)) {
                a.said = now;
                feed::Post("%s handed in the order. Go to them within a minute to see the cutscene together",
                           session::DisplayName(a.player).c_str());
                LOG("[scene] player %d waits for you with a cutscene, %.0f m from you", a.player + 1, metres);
            }
        }
        const bool scene = Holds(a.handle, a.terminal);
        if (scene && a.go && !a.near_by) {
            LOG("[scene] player %d finished %016llX, too far from you: yours stays open, walk in for its scene", a.player + 1, static_cast<unsigned long long>(a.handle));
            feed::Post("%s went ahead. Go to the same place to see the cutscene", session::DisplayName(a.player).c_str());
            return true;
        }
        if constexpr (kSharedStory) {
            if (a.go && LeavesOpen(a.script, Age(now, a.since))) return LeaveOpen(a, now), true;
        }
        if (free_ms < 500) return false;
        if (!a.answered) {
            a.answered = true;
            Tell(net::kOrderReady, a.handle);
            LOG("[orders] player %d is about to finish %016llX: ready", a.player + 1, static_cast<unsigned long long>(a.handle));
        }
        if (!a.go || !MayFinishFor(a.terminal || scene, boss, Age(now, a.since))) return false;
        if (!a.went) a.went = now;
        if (a.terminal && orders::OwnCopies(a.handle) && orders::IsShared(a.handle)) {
            // The native Put completes this order. Do not manufacture a zero-piece result while it still can.
            const bool can = RecordCount(a.handle) > 0 && !sharedcargo::HandInRefused(a.handle);
            if (WaitsForLinked(can, Age(now, a.went))) return false;
            selfcheck::Auto("handin-both", false, "%016llX: its linked cargo was not handed in here (%s), finished without it",
                            static_cast<unsigned long long>(a.handle), can ? "10 s" : "none here, or refused");
        }
        const bool copy = a.terminal && !orders::OwnCopies(a.handle) && sharedcargo::HandsInToo(a.handle);
        if (LeftToHandIn(a.terminal, copy, Age(now, a.went))) return false;
        if (copy) selfcheck::Auto("handin-both", false, "%016llX: its cargo was not handed in here within 2.5 s, finished without it", static_cast<unsigned long long>(a.handle));
        feed::Post(a.terminal ? "%s handed in the order" : "%s finished the order", session::DisplayName(a.player).c_str());
        const bool ok = RequestFinish(in.p);
        if (scene) {
            if (ok) g_together_ms = now;
            std::lock_guard<std::mutex> l(g_held_mu);
            g_held = {};  // asked for here meanwhile too
        }
        LOG("[orders] %016llX %s here with player %d", static_cast<unsigned long long>(a.handle),
            ok ? "finished" : "could NOT be finished", a.player + 1);
        return true;
    });
}

// After the first order's scenes a script opens the route tutorial, the ring menu, and the second order goes on from there. Who lost
// those scenes gets that order from FollowHostStory instead, without the tutorial (public #66).
void CheckTutorial(std::uint64_t free_ms) {
    const std::uint64_t first = g_first_done_ms;
    Inst in;
    if (!first || free_ms < 3000 || !trace::SeesScriptPages() || !FindByHandle(kSecondOrder, &in) || in.state != 0x14) return;
    g_first_done_ms = 0;
    const std::uint64_t page = trace::RingPageMs();
    selfcheck::Auto("route-tutorial", page >= first, "the second order is in progress %llu s after the first, started by %s; the route tutorial %s",
                    static_cast<unsigned long long>(Age(GetTickCount64(), first) / 1000), g_started_by_mod == kSecondOrder ? "the mod" : "this game",
                    page >= first ? "was opened" : "was NOT opened");
}

// `quiet_ms`: since the last scene here.
void FollowHostStory(std::uint64_t now, std::uint64_t free_ms, std::uint64_t quiet_ms) {
    std::erase_if(g_host_done, [&](HostStory& h) {
        for (const Asked& a : g_asked)
            if (a.handle == h.handle) return false;  // finished with the others, when they say so
        Inst in;
        if (!FindByHandle(h.handle, &in)) {
            if (h.left) LOG("[orders] %016llX was left open here and is not in this game any more", static_cast<unsigned long long>(h.handle));
            return true;
        }
        const unsigned long long open_min = h.left ? Age(now, h.left) / 60000 : 0;
        switch (AfterHostDone(in.state, TerminalPieces(in.res), RecordCount(h.handle))) {
            case HostDone::drop:
                if (h.left) {
                    std::lock_guard<std::mutex> l(g_finished_mu);
                    if (in.state == 0x28 || g_finished.Has(h.handle, now))
                        selfcheck::Auto("script-order", true, "%016llX, left open here, is finished here too, %llu min later", static_cast<unsigned long long>(h.handle), open_min);
                    else  // another save, or given up
                        LOG("[orders] %016llX was left open here and is not in progress any more, state %X, not finished", static_cast<unsigned long long>(h.handle), in.state);
                }
                return true;
            case HostDone::wait:
                if (h.left && now - h.said >= 600000) {  // never open for good without a word
                    h.said = now;
                    LOG("[orders] %016llX is still open here, %llu min after a script finished it for another player", static_cast<unsigned long long>(h.handle), open_min);
                    if (open_min >= 30) selfcheck::Auto("script-order", false, "%016llX is still open here after %llu min", static_cast<unsigned long long>(h.handle), open_min);
                }
                if (!h.told && now - h.seen > 60000) {
                    h.told = true;
                    const std::string name = NameOf(in.res, ClassOf(in.res));
                    LOG("[orders] %s finished %016llX; here it is still in progress and yours to finish",
                        session::MyPlayer() == 0 ? "a guest" : "the host", static_cast<unsigned long long>(h.handle));
                    feed::Post("%s finished \"%s\". Finish yours too to go on with the story",
                               session::MyPlayer() == 0 ? "A guest" : "The host", name.c_str());
                }
                return false;
            case HostDone::finish: break;
        }
        if (free_ms < 3000 || InBossFight(game::ReadGameState().lo)) return false;
        const bool ok = RequestFinish(in.p);
        LOG("[orders] %s finished %016llX with the only cargo: %s here", session::MyPlayer() == 0 ? "a guest" : "the host",
            static_cast<unsigned long long>(h.handle), ok ? "finished" : "could NOT be finished");
        return true;
    });
    std::uint64_t in_progress = 0;
    if (!g_host_next.empty())
        ForEachInst([&](const Inst& in) { return StoryMain(in.handle) && in.state == 0x14 ? (in_progress = in.handle, true) : false; });
    std::erase_if(g_host_next, [&](HostStory& h) {
        Inst in;
        if (!FindByHandle(h.handle, &in) || in.state != 0xA) return true;  // started or finished here on its own
        const std::uint64_t done = g_story_done_ms.load();
        if (g_joining.handle || sceneplay::Playing() || !g_asked.empty()) return false;
        if (!MayStartNext(in_progress != 0, free_ms, quiet_ms, done && now - done < 600000, h.terminal && !RoomToCome())) {
            if (!h.told) {
                h.told = true;
                LOG("[orders] %s order %016llX waits here: %s", session::MyPlayer() == 0 ? "a guest's" : "the host's",
                    static_cast<unsigned long long>(h.handle),
                    in_progress ? "another story order is still in progress" : "a scene or a menu just ended");
                if (!in_progress) feed::Post("%s took \"%s\". It starts here once the game is ready", session::MyPlayer() == 0 ? "A guest" : "The host", NameOf(in.res, ClassOf(in.res)).c_str());
            }
            return false;
        }
        const bool host = session::MyPlayer() == 0;  // the host's start goes on to the other guests
        if (orders::StartShared(const_cast<char*>(in.p)))
            NoteStarted(in.handle, host ? "started here for a guest" : "started here for the host", host || in.handle == kSecondOrder, host && h.terminal), in_progress = in.handle,  // the host hears that its cargo is split
                g_started_by_mod = in.handle;
        else {
            ++h.attempts;
            LOG("[orders] start %016llX failed on attempt %u/3", static_cast<unsigned long long>(in.handle), h.attempts);
            return h.attempts >= 3;
        }
        return true;
    });
}

constexpr std::uint16_t kTerminalStart = 0x8000;
void Notice(std::uint8_t what, const Inst& in, bool terminal = false) {
    net::OrderNotice n;
    n.what = what, n.state = in.state, n.handle = in.handle;
    if (what == 1 && terminal) n.state |= kTerminalStart;
    std::memcpy(n.uuid, in.uuid, 16);
    session::QueueOrderNotice(n);
}

// Story orders finished here lately: a guest who loads a copy of this world from before has them in progress. Under g_taken_mu.
constexpr std::uint64_t kDoneMs = 300000;
struct DoneHere {
    Inst order;
    std::uint64_t at = 0;
};
std::vector<DoneHere> g_done;

std::uint64_t __fastcall CompleteDetour(void* a, void* inst, void* entry, void* d) {
    Inst in;
    const bool have = inst && ReadInst(static_cast<const char*>(inst), &in);
    std::uint64_t r;
    {
        facts::Unnoted finish;  // the others finish the order themselves
        score::Finishing told(in.handle, in.uuid);
        r = g_complete(a, inst, entry, d);
    }
    if (have) {
        if (StoryMain(in.handle)) {
            g_story_done_ms.store(GetTickCount64());
            std::lock_guard<std::mutex> l(g_finished_mu);
            g_finished.Add(in.handle, GetTickCount64());
            if (in.handle == kReturnHome && session::PartnerConnected()) g_first_done_ms = g_together_ms = GetTickCount64();
        }
        std::lock_guard<std::mutex> l(g_taken_mu);
        std::erase(g_taken, in.handle);
        if (StoryMain(in.handle) && g_done.size() < 32) g_done.push_back({in, GetTickCount64()});
    }
    if (have) {
        const auto output = OutputFor(g_logged.fetch_add(1), true);
        ReadInst(static_cast<const char*>(inst), &in);
        if (output.log) LogResource("completed", in);
        if (output.notify) Notice(2, in);
        std::lock_guard<std::mutex> l(g_mutex);
        g_grades_due = GetTickCount64() + 3000;
    }
    return r;
}

std::uint64_t __fastcall LikesDetour(void* likes, void* b, void* c, void* d) {
    std::uint64_t in[5] = {}, before[5] = {}, after[5] = {};
    if (likes) game::ReadMemory(likes, in, sizeof(in));
    std::uint64_t none[5] = {};
    if (score::NoteLikes(in)) likes = none;  // a guest's lost cargo: theirs
    else visit::NoteLikes(in);
    for (int i = 0; i < 5; ++i) Rec64(i, &before[i]);
    const std::uint64_t r = g_likes(likes, b, c, d);
    for (int i = 0; i < 5; ++i) Rec64(i, &after[i]);
    if (g_logged.fetch_add(1) < 400)
        LOG("[orders] likes given (delivery, battle, stealth, service, bridge link): %llu %llu %llu %llu %llu; "
            "added after the difficulty: %lld %lld %lld %lld %lld",
            static_cast<unsigned long long>(in[0]), static_cast<unsigned long long>(in[1]),
            static_cast<unsigned long long>(in[2]), static_cast<unsigned long long>(in[3]),
            static_cast<unsigned long long>(in[4]), static_cast<long long>(after[0] - before[0]),
            static_cast<long long>(after[1] - before[1]), static_cast<long long>(after[2] - before[2]),
            static_cast<long long>(after[3] - before[3]), static_cast<long long>(after[4] - before[4]));
    std::lock_guard<std::mutex> l(g_mutex);
    g_grades_due = GetTickCount64() + 3000;
    return r;
}

}  // namespace

bool ReadPorter(std::array<std::uint64_t, 5>* likes, std::array<std::uint8_t, 5>* levels) {
    for (int c = 0; c < 5; ++c) {
        std::uint32_t level = 0;
        std::uint64_t first = 0, again = 0;
        if (!Rec32(c, &level) || !Rec64(c, &first) || !Rec64(c, &again) || first != again || first > 9999999999ull || level > 255)
            return false;
        (*likes)[c] = first, (*levels)[c] = static_cast<std::uint8_t>(level);
    }
    return true;
}

void NoteSceneWaits() {
    if (g_together_ms) g_together_ms = GetTickCount64();
}

bool SceneMayWait() { return g_waits.load(std::memory_order_relaxed); }
bool HoldScene() {
    std::lock_guard<std::mutex> l(g_scene_mu);
    if (!g_hand_in.handle || GetTickCount64() - g_hand_in.since > 62000) return false;  // never longer, whatever else fails
    if (!std::exchange(g_hand_in.scene, true))
        LOG("[scene] the cutscene of the hand-in %016llX waits for the others", static_cast<unsigned long long>(g_hand_in.handle));
    return true;
}

bool NoteCutscene(const std::array<std::uint8_t, 16>& network, int node, const void* instance) {
    const std::uint64_t now = GetTickCount64();
    net::OrderNotice n;
    {
        std::lock_guard<std::mutex> l(g_scene_mu);
        g_scene_here = network, g_scene_here_ms = now;
        if (!g_handed_in || node < 0) return false;
        n.handle = std::exchange(g_handed_in, 0);
        if (now - g_handed_in_ms > 5000) return false;
    }
    // What the terminal's own scenes set since this player opened it (its first facts come some 50 ms before the state is
    // seen here, 2026-12-24 02:01:02), and which of them wait for this one.
    net::SceneSteps steps;
    steps.id = static_cast<std::uint32_t>(now), steps.handle = n.handle;
    steps.callers = sceneplay::Callers(instance);
    const std::uint64_t opened = g_terminal_ms;
    steps.facts = facts::Since(opened ? opened - 500 : now - 10000);
    if (opened) steps.areas = qpid::ConnectedSince();
    session::QueueSceneSteps(steps);
    for (const net::SceneCaller& c : steps.callers) {
        sceneplay::Key key;
        std::copy(std::begin(c.network), std::end(c.network), key.begin());
        LOG("[scene] waits for its end: network %s, node %d", sceneplay::Hex(key).c_str(), c.node);
    }
    n.what = net::kOrderScene, n.state = static_cast<std::uint16_t>(node);
    std::memcpy(n.uuid, network.data(), 16);
    session::QueueOrderNotice(n);
    history::Note(session::MyPlayer(), "delivered", history::Order(n.handle));
    LOG("[scene] the cutscene of the hand-in %016llX: the others are told; %zu network(s) wait for its end, %zu area(s) connected, %zu facts since %s",
        static_cast<unsigned long long>(n.handle), steps.callers.size(), steps.areas.size(), steps.facts.size(),
        opened ? "the terminal was opened" : "10 s ago");
    return true;
}

namespace {
// The steps of an order (docs/re/st2-0.4.0-compare.md, "Order steps"), log only: which game ran which step, and when. A step's resource (instance
// +0x10): its number +0x10, its order +0x20, its place in the order +0x28.
using SectionFn = std::uint8_t(__fastcall*)(char* step, std::uint8_t on, void* info, std::uint8_t done);
SectionFn g_section = nullptr;
std::uint8_t __fastcall SectionDetour(char* step, std::uint8_t on, void* info, std::uint8_t done) {
    const std::uint8_t r = g_section(step, on, info, done);
    struct { std::uint64_t id[2]; std::uint64_t order; std::int32_t at; } s{};
    const char* res = nullptr;
    if (!game::ReadMemory(step + 0x10, &res, 8) || !game::ReadMemory(res + 0x10, &s, 28)) return r;
    static std::mutex s_lock;
    static std::map<std::array<std::uint64_t, 2>, int> s_last;
    static int s_lines = 0;
    std::lock_guard<std::mutex> l(s_lock);
    const int now = on | done << 1 | r << 2;
    const auto [it, first] = s_last.try_emplace({s.id[0], s.id[1]}, now);
    if ((!first && it->second == now) || s_lines >= 1500) return r;
    it->second = now, ++s_lines;
    LOG("[steps] %s: step %d of %016llX (%016llX%016llX), done %u, answer %u, you are player %d", on ? "begins" : "ends", s.at, static_cast<unsigned long long>(s.order),
        static_cast<unsigned long long>(s.id[0]), static_cast<unsigned long long>(s.id[1]), done, r, session::MyPlayer());
    return r;
}
}  // namespace

void Install() {
    const game::Addresses& a = game::Get();
    if constexpr (kDevTools)
        if (a.section_run) hooks::Create("section_run", reinterpret_cast<SectionFn>(a.section_run), &SectionDetour, &g_section);
    if (!a.mission_steps || !hooks::Create("mission_steps", reinterpret_cast<StepsFn>(a.mission_steps), &StepsDetour, &g_put_steps))
        LOG("[orders] the story's steps are not shared: no hook");
    if (a.complete_mission) hooks::Create("complete_mission", reinterpret_cast<CompleteFn>(a.complete_mission), &CompleteDetour, &g_complete);
    if (!a.order_event || !hooks::Create("order_event", reinterpret_cast<EventFn>(a.order_event), &EventDetour, &g_event))
        LOG("[orders] a story order's finish is not shared: no hook");
    if (a.add_likes) hooks::Create("add_likes", reinterpret_cast<LikesFn>(a.add_likes), &LikesDetour, &g_likes);
    LOG("[orders] the orders logger is on: missions started and completed, their cargo, the other players' copies, "
        "likes and porter levels%s%s", a.event_timer_global ? "" : " (no timers: an address is missing)",
        a.play_record_global && a.play_record_key32 && a.play_record_key64 ? "" : " (no porter levels: an address is missing)");
}

void NoteStarted(std::uint64_t handle, const char* how, bool share, bool terminal) {
    const std::uint64_t now = GetTickCount64();
    if (!std::strcmp(how, "accepted at a terminal")) {
        history::Note(session::MyPlayer(), "accepted", history::Order(handle));
        if (StoryMain(handle)) {
            std::lock_guard<std::mutex> l(g_step_mu);
            g_took = handle, g_took_ms = now;
        }
    }
    if (share || std::strstr(how, "for the host")) {  // taken here (a refused guest start is not)
        std::lock_guard<std::mutex> l(g_taken_mu);
        if (std::find(g_taken.begin(), g_taken.end(), handle) == g_taken.end() && g_taken.size() < 256)
            g_taken.push_back(handle);
    }
    {
        std::lock_guard<std::mutex> l(g_mutex);
        if (!g_recent.First(handle, now, share) && !terminal) return;
        if (g_pending.size() < 64) g_pending.push_back({handle, now + 2000, 0});
    }
    const auto output = OutputFor(g_logged.fetch_add(1), share);
    if (!output.log && !output.notify) return;
    Inst in;
    if (!FindByHandle(handle, &in)) {
        if (output.log) LOG("[orders] %s: %016llX (no instance found)", how, static_cast<unsigned long long>(handle));
        return;
    }
    if (output.log) LogResource(how, in);
    if (output.notify) Notice(1, in, terminal);
}

// Every mission instance the game holds, once a run (tools/mission_catalog.py joins it with the wiki's order list into
// docs/re/mission-catalog.md). Names are in the game's language.
void LogCatalog() {
    int n = 0;
    ForEachInst([&](const Inst& in) {
        const std::string cls = ClassOf(in.res);
        LOG("[missions] %d %016llX type %u (%s) state %s (0x%X) flags 0x%X %s uuid %s \"%s\"", n++,
            static_cast<unsigned long long>(in.handle), static_cast<unsigned>(in.handle >> 32) & 0x3F,
            TypeName(static_cast<unsigned>(in.handle >> 32) & 0x3F), StateName(in.state), in.state, in.flags,
            cls.c_str(), Hex(in.uuid, 16).c_str(), NameOf(in.res, cls).c_str());
        return false;
    });
    LOG("[missions] %d mission instance(s) in this save (the catalog above)", n);
}

// The resend runs 5 s, 30 s and 90 s after a guest connects: a guest still loading its save has no instance to start
// yet (Codex, Q4: one resend per connect could be lost). A guest that has the order skips it (StartShared).
std::atomic<int> g_resend{0};  // 1: a guest connected, 2: one got a copy of this world (set from any thread)
std::uint64_t g_resend_at[3] = {};
void ResendActive(bool copied) { g_resend.store(copied ? 2 : 1); }

void Tick(std::uint64_t now, bool ready, bool world) {
    if (!(game::ReadGameState().lo & 1)) g_terminal_ms = 0;  // bit 0: TerminalOperation
    else if (!g_terminal_ms) g_terminal_ms = now, qpid::TerminalOpened();
    static std::uint64_t s_scene = 0;  // when a scene last played here
    if (game::ReadGameState().cutscene) s_scene = now;
    static bool s_copied = false;
    if (const int why = g_resend.exchange(0)) s_copied = why == 2, g_resend_at[0] = now + 5000, g_resend_at[1] = now + 30000, g_resend_at[2] = now + 90000;
    // Keep due resends and incoming notices queued. Resolve instances only in the loaded save.
    static bool waiting = false;
    static std::uint64_t s_free = 0, s_story = 0;  // since when the game is free: no scene, menu or loading
    static std::vector<session::PartnerOrder> partner;  // started and completed ones wait here for a playable save
    session::TakePartnerOrders(&partner);
    static std::uint32_t s_world = 0;
    static bool restore=true;
    if (!session::PartnerConnected()) restore=true;
    const std::uint32_t world_now = session::World();
    std::erase_if(partner, [&](const session::PartnerOrder& po) { return po.notice.world != world_now; });
    if (world_now && world_now != s_world) {  // another save at the host: what its last world still asked for is over
        if (s_world)
            LOG("[orders] the host's world is another one now: %zu finish(es), %zu start(s) and %zu cutscene(s) of the last one dropped",
                g_host_done.size(), g_host_next.size(), g_asked.size());
        if (s_world) orders::ResetShared();
        restore=true;
        s_world = world_now;
        ForgetHostStory("another world");
        g_asked.clear(), g_connects.clear(), g_joining = {}, g_their_step = {};
        g_step_run.store(0);
        history::Note(session::MyPlayer(), "loaded a world", std::to_string(world_now));
        g_first_done_ms = 0, g_started_by_mod = 0;
        {
            std::lock_guard<std::mutex> l(g_taken_mu);
            g_done.clear();
        }
        if (session::MyPlayer() == 0 && session::PartnerConnected()) ResendActive();
    }
    std::erase_if(partner, [](const session::PartnerOrder& po) {
        return po.notice.what >= net::kOrderAsk ? (NoteSharedFinish(po.player, po.notice), true) : false;
    });
    if (partner.size() > 64) partner.erase(partner.begin(), partner.end() - 64);
    ShareFinishes(now, ready && s_free ? now - s_free : 0, world);
    if (!ready) {
        s_free = 0;
        if (!waiting && session::PartnerConnected()) {
            waiting = true;
            LOG("[orders] waiting for playable save before syncing orders");
        }
        return;
    }
    if (restore && world_now && session::PartnerConnected() && session::MyPlayer()>=0) {
        bool found=false;
        ForEachInst([&](const Inst& in) {
            found=true;
            if (orders::Restorable(in.handle,in.state))
                orders::RestoreShared(in.handle,session::MyPlayer()>0);
            return false;
        });
        if (found) restore=false;
    }
    if (!s_free) s_free = now;
    if (waiting) {
        waiting = false;
        LOG("[orders] playable save ready, resuming order sync");
    }
    bool resend = false;
    for (std::uint64_t& at : g_resend_at)
        if (at && now >= at) at = 0, resend = true;
    if (resend && session::MyPlayer() == 0) {
        int n = 0;
        ForEachInst([&](const Inst& in) {
            const unsigned t = static_cast<unsigned>(in.handle >> 32) & 0x3F;
            // Orders only (no free missions), with a handle the same in every save (bit 28 clear).
            if (IsTaken(in) && t != 8 && !(in.handle & 0x10000000) && n < 16) Notice(1, in), ++n;
            return false;
        });
        LOG("[orders] a guest joined: %d order(s) taken here told to the players again", n);
        std::vector<DoneHere> done;
        {
            std::lock_guard<std::mutex> l(g_taken_mu);
            std::erase_if(g_done, [&](const DoneHere& d) { return now - d.at > kDoneMs; });
            if (s_copied) done = g_done;  // in the guest's copy they may still be in progress
        }
        for (const DoneHere& d : done) Notice(2, d.order);
    }
    static bool s_first = false;
    static std::uint64_t s_catalog_ms = 0;
    if (s_first && s_catalog_ms != ~0ull) {  // 10 s after the save's first porter levels, once a run
        if (!s_catalog_ms) s_catalog_ms = now + 10000;
        else if (now >= s_catalog_ms) s_catalog_ms = ~0ull, LogCatalog();
    }
    if (!s_first && game::Get().play_record_global) {
        std::uint32_t level = 0;
        if (Rec32(0, &level) && level > 0) s_first = true, LogGrades("this save");
    }
    std::vector<Pending> due;
    bool grades = false;
    {
        std::lock_guard<std::mutex> l(g_mutex);
        for (Pending& p : g_pending)
            if (p.at && now >= p.at) due.push_back(p), p.step == 0 ? (p.step = 1, p.at = now + 10000) : (p.at = 0);
        std::erase_if(g_pending, [](const Pending& p) { return p.at == 0; });
        if (g_grades_due && now >= g_grades_due) grades = true, g_grades_due = 0;
    }
    for (const Pending& p : due) {
        Inst in;
        const bool have = FindByHandle(p.handle, &in);
        LOG("[orders] %016llX %s later: state %s, flags 0x%X", static_cast<unsigned long long>(p.handle),
            p.step == 0 ? "2 s" : "12 s", have ? StateName(in.state) : "(no instance)", have ? in.flags : 0u);
        LogRecords(p.handle, "its cargo");
        LogTimers(p.handle);
    }
    if (grades) LogGrades("after a delivery");
    // The other players' orders: this game's own copy of the same mission.
    for (const session::PartnerOrder& po : partner) {
        auto n = po.notice;
        const bool terminal = n.what == 1 && (n.state & kTerminalStart);
        if (terminal) n.state &= 0x7fff;
        Inst in;
        if (terminal && po.player > 0) history::Note(po.player, "accepted", history::Order(n.handle));
        const bool stable = !(n.handle & 0x10000000);
        const bool by_handle = stable && FindByHandle(n.handle, &in);
        const bool found = by_handle || FindByUuid(n.uuid, &in);
        const bool confirmed = terminal && by_handle && !std::memcmp(n.uuid, in.uuid, 16) &&
            StartsSoon(in.handle);
        LOG("[orders] player %d %s %s %016llX (state there %s), uuid %s: in this game %s", po.player + 1,
            n.what == 1 ? "started" : "completed", TypeName(static_cast<unsigned>(n.handle >> 32) & 0x3F),
            static_cast<unsigned long long>(n.handle), StateName(n.state), Hex(n.uuid, 16).c_str(),
            found ? (by_handle ? "found by its handle" : "found by its uuid (another handle)") : "NOT found");
        if (found) {
            LogResource("  the same mission here", in);
            LogRecords(in.handle, "its cargo here");
            const bool follow = po.player == 0 && by_handle && session::MyPlayer() > 0;
            if (po.player > 0 && by_handle && session::MyPlayer() == 0 && n.what == 2 && StoryMain(in.handle)) {
                // Never started here for it: c172ed0 did, and a late notice of "Return Home", which the host had just
                // finished together with the others (available again), started it a second time (2026-12-24 02:22:45),
                // breaking the next order's scene. Only one in progress here is followed.
                if (in.state == 0x14) Keep(&g_host_done, in.handle, now);
                else LOG("[orders] a guest finished %016llX; here it is not in progress (state %s): left alone",
                         static_cast<unsigned long long>(in.handle), StateName(in.state));
            } else if (po.player > 0 && by_handle && session::MyPlayer() == 0 && n.what == 1 && StoryMain(in.handle)) {
                // Player 2 took order 003 and the host had to take it too (the owner, 2026-12-26).
                if (FollowsStart(in.state, in.flags)) Keep(&g_host_next, in.handle, now, confirmed);
                else if (in.state == 0x14) orders::ShareFirstCargo(in.handle);  // taken here before that guest came
            } else if (follow && StoryMain(in.handle)) {
                if (n.what == 1 && FollowsStart(in.state, in.flags)) Keep(&g_host_next, in.handle, now, confirmed);
                else if (n.what == 1) LOG("[orders] the host's order %016llX was finished here before or is in progress (state %s, flags 0x%X): not started again",
                                          static_cast<unsigned long long>(in.handle), StateName(in.state), in.flags);
                else Keep(&g_host_done, in.handle, now), std::erase_if(g_host_next, [&](const HostStory& h) { return h.handle == in.handle; });
            } else if (follow && n.what == 1 &&
                orders::StartShared(const_cast<char*>(in.p)))
                NoteStarted(in.handle, "started here for the host", false);  // its pieces here, 2 s and 12 s on
        }
    }
    partner.clear();
    CheckTutorial(now - s_free);
    FollowStep(now, now - s_free);
    if (!session::PartnerConnected() || session::MyPlayer() < 0) ForgetHostStory("no partner is connected");
    else if (now - s_story >= 1000) s_story = now, FollowHostStory(now, now - s_free, now - s_scene);
}

// By the same ways as the host's messages: they wait for a free moment, and know which starts and finishes are safe.
bool Correct(const net::TableDiff& d, std::uint64_t now) {
    Inst in;
    if (!FindByHandle(d.key, &in)) return false;
    const bool story = StoryMain(in.handle);
    if ((d.host.value & net::kInProgress) && !(d.here.value & net::kInProgress)) {
        if (story) return FollowsStart(in.state, in.flags) && (Keep(&g_host_next, in.handle, now), true);
        if (!orders::StartShared(const_cast<char*>(in.p))) return false;
        NoteStarted(in.handle, "started here: the host has it in progress", false);
        return true;
    }
    if (story && d.host.value == net::kDone && (d.here.value & net::kInProgress)) return Keep(&g_host_done, in.handle, now), true;
    return false;
}

}  // namespace ds2coop::orderlog
