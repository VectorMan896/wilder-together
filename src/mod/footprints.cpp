#include "mod/footprints.hpp"

#include <atomic>
#include <cmath>
#include <iterator>
#include <mutex>
#include <utility>
#include <vector>

#include "mod/bodies_logic.hpp"
#include "mod/castload.hpp"
#include "mod/footprint_rules.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/selfcheck.hpp"

namespace ds2coop::footprints {
namespace {

// The game's EDSFootImpactColorType is SamDef, SamGuard, Enemy, Network, Porter, Tomorrow, written as 0, 70, 200, 180, 0, 104.
constexpr std::uint8_t kNetworkColour = 180;
constexpr int kNetworkPath = 1;  // the type of a path whose footprints get that colour
// A step mark about to be made: its colour, and whether it gets no picture (DoNotCreateDecal).
constexpr std::size_t kMarkColour = 0xA6, kMarkNoPicture = 0xA8;
constexpr std::size_t kRepEntity = 0xE50;
// DSRoadDecalManager: its resource, the decals' system, the footprint's DecalResource.
constexpr std::size_t kManagerResource = 0x38, kManagerDecals = 0x40, kManagerFootprint = 0xF0;

constexpr double kMarksWithin = 35;   // m: past 40 a body's step events are dropped (mute.cpp, kSoundRange)
constexpr double kTrailWithin = 100;  // m: the game lays the footprints of the ground around you only
constexpr std::uint8_t kTestColours[] = {0, 24, 48, 70, 96, 104, 128, 152, 180, 200, 224, 248};
constexpr unsigned kTestMarks = 4;  // of each colour

struct Shown {  // written by the game's worker threads too
    std::atomic<void*> body{nullptr};
    std::atomic<unsigned> marks{0}, bare{0}, laid{0};  // step marks, those without a picture, footprints of the trail
};
Shown g_shown[bodies::kSlots];  // 0: you
std::atomic<bool> g_test{false};
std::atomic<unsigned> g_test_marks{0};

struct Order {
    std::uint32_t id;
    bool remove;                // the path that has this id now goes first. Never without one: the game then lays all its footprints anew
    std::vector<Point> points;  // the new path, may be empty
};
std::mutex g_mutex;
std::vector<Order> g_orders;
std::atomic<const char*> g_manager{nullptr};

template <class T>
T At(const void* p, std::size_t off) {
    return *reinterpret_cast<const T*>(static_cast<const char*>(p) + off);
}

// Makes a player body's step mark ready: what it looks and sounds like.
using MarkFn = void(__fastcall*)(void* rep, char* mark, void* entity, std::uint8_t part, void* material);
MarkFn g_mark = nullptr;
void __fastcall MarkDetour(void* rep, char* mark, void* entity, std::uint8_t part, void* material) {
    g_mark(rep, mark, entity, part, material);
    void* const walker = At<void*>(rep, kRepEntity);
    for (int s = 0; walker && s < bodies::kSlots; ++s) {
        Shown& b = g_shown[s];
        if (b.body.load(std::memory_order_relaxed) != walker) continue;
        if (mark[kMarkNoPicture]) {
            ++b.bare;
            return;
        }
        ++b.marks;
        if (s) {
            mark[kMarkColour] = static_cast<char>(kNetworkColour);
        } else if (g_test.load(std::memory_order_relaxed)) {
            const unsigned n = g_test_marks++;
            const std::uint8_t colour = kTestColours[n / kTestMarks % std::size(kTestColours)];
            mark[kMarkColour] = static_cast<char>(colour);
            if (n % kTestMarks == 0) LOG("[prints] colour test: from step mark %u on, colour %u", n + 1, colour);
        }
        return;
    }
}

struct Path {
    int count, room;
    const Point* points;
};
using PathAddFn = void(__fastcall*)(void*, std::uint32_t id, const Path*, std::uint32_t seed, int type);
using PathRemoveFn = void(__fastcall*)(void*, std::uint32_t id);

// The trail's own update: its paths are changed here only, where the game changes them too.
using TrailUpdateFn = void(__fastcall*)(char* manager);
TrailUpdateFn g_trail_update = nullptr;
void __fastcall TrailUpdateDetour(char* manager) {
    g_manager.store(manager, std::memory_order_relaxed);
    if (At<void*>(manager, kManagerResource)) {  // null: the game takes no path yet
        std::vector<Order> orders;
        {
            std::lock_guard lock(g_mutex);
            orders.swap(g_orders);
        }
        for (const Order& o : orders) {
            if (o.remove) reinterpret_cast<PathRemoveFn>(game::Get().trail_path_remove)(nullptr, o.id);
            const Path path{static_cast<int>(o.points.size()), static_cast<int>(o.points.size()), o.points.data()};
            if (path.count) reinterpret_cast<PathAddFn>(game::Get().trail_path_add)(nullptr, o.id, &path, o.id * 0x9E3779B9u, kNetworkPath);
        }
    }
    g_trail_update(manager);
}

// Puts one decal on the ground. Counted only: that the game laid footprints of ours.
using DecalFn = void*(__fastcall*)(void* system, void* resource, void* on, void* pos, void* normal, void* forward, float turn, void* place,
                                   std::uint32_t id, std::uint32_t, std::uint32_t flags, std::uint32_t colour, float);
DecalFn g_decal = nullptr;
void* __fastcall DecalDetour(void* system, void* resource, void* on, void* pos, void* normal, void* forward, float turn, void* place,
                             std::uint32_t id, std::uint32_t zero, std::uint32_t flags, std::uint32_t colour, float last) {
    void* const made = g_decal(system, resource, on, pos, normal, forward, turn, place, id, zero, flags, colour, last);
    const int slot = SlotOfPath(id);
    const char* const manager = g_manager.load(std::memory_order_relaxed);
    if (made && slot > 0 && slot < bodies::kSlots && manager && system == At<void*>(manager, kManagerDecals) &&
        resource == At<void*>(manager, kManagerFootprint))
        ++g_shown[slot].laid;
    return made;
}

struct Trail {  // game thread
    Walk walk;
    unsigned pieces = 0;  // laid down since the world loaded
    double last[3] = {};
    unsigned long long noted = 0;
    double near_m = 0;               // walked near you since the last look at the marks
    double piece_at[3] = {};         // the last piece near you: its middle
    unsigned long long piece_ms = 0;  // when it was given to the game, 0: none to check
};
Trail g_trails[bodies::kSlots];
double g_you[3] = {};
bool g_have_you = false;
int g_scans = -1;
bool g_scanned = false;

double FromYou(const double p[3]) { return g_have_you ? std::hypot(p[0] - g_you[0], p[1] - g_you[1], p[2] - g_you[2]) : 1e9; }

void LayDown(int slot, std::vector<Point> points, unsigned long long now) {
    Trail& t = g_trails[slot];
    const Point& mid = points[points.size() / 2];
    const double at[3] = {mid.pos[0], mid.pos[1], mid.pos[2]};
    if (FromYou(at) < kTrailWithin) {
        for (int i = 0; i < 3; ++i) t.piece_at[i] = at[i];
        if (!t.piece_ms) t.piece_ms = now, g_shown[slot].laid = 0;
    }
    if (t.pieces < 3) LOG("[prints] body %d: %zu points of its walk go into the footprint trail", slot, points.size());
    std::lock_guard lock(g_mutex);
    g_orders.push_back({PathId(slot, t.pieces), t.pieces >= kPieces, std::move(points)});
    ++t.pieces;
}

void ClearTrails() {
    std::lock_guard lock(g_mutex);
    g_orders.clear();
    for (int s = 1; s < bodies::kSlots; ++s) {
        for (unsigned i = 0; i < g_trails[s].pieces && i < kPieces; ++i) g_orders.push_back({PathId(s, i), true, {}});
        g_trails[s] = {};
        g_shown[s].laid = 0;
    }
}

}  // namespace

bool ColourTest() { return g_test.load(); }
void SetColourTest(bool on) {
    g_test_marks = 0;
    g_test = on;
    LOG("[prints] colour test %s", on ? "on: walk 60 m in a line, scan, take a picture; the first colour is the game's own" : "off");
}

void Install() {
    const game::Addresses& a = game::Get();
    const bool marks = a.step_mark && hooks::Create("step_mark", a.step_mark, &MarkDetour, &g_mark);
    const bool trail = a.trail_update && a.trail_path_add && a.trail_path_remove && a.decal_make &&
                       hooks::Create("decal_make", a.decal_make, &DecalDetour, &g_decal) &&
                       hooks::Create("trail_update", a.trail_update, &TrailUpdateDetour, &g_trail_update);
    LOG("[prints] the other players' footprints: step marks %s, trail %s", marks ? "ready" : "address missing", trail ? "ready" : "address missing");
}

void NoteBody(int slot, void* body, const double pos[3], bool on_foot, unsigned long long now) {
    if (slot < 1 || slot >= bodies::kSlots) return;
    g_shown[slot].body.store(body, std::memory_order_relaxed);
    if (!g_trail_update) return;
    Trail& t = g_trails[slot];
    const double moved = std::hypot(pos[0] - t.last[0], pos[1] - t.last[1], pos[2] - t.last[2]);
    if (on_foot && now - t.noted < kGapMs && moved < kJump && FromYou(pos) < kMarksWithin) t.near_m += moved;
    for (int i = 0; i < 3; ++i) t.last[i] = pos[i];
    t.noted = now;
    if (auto piece = on_foot ? t.walk.At(pos, now) : t.walk.End()) LayDown(slot, std::move(*piece), now);
}

void NoteScans(std::uint8_t scans) {
    g_scanned = g_scans >= 0 && scans != g_scans;
    g_scans = scans;
}

void Tick(void* local_entity, bool loading, unsigned long long now) {
    static void* s_entity = nullptr;
    if (loading || local_entity != s_entity) {  // another world, or this one again: the game has dropped every footprint
        static bool s_cleared = false;
        if (!loading || !s_cleared) ClearTrails();
        s_cleared = loading;
        s_entity = local_entity;
    }
    game::WorldTransform w{};
    g_have_you = local_entity && !loading && game::GetWorldTransform(local_entity, &w);
    for (int i = 0; i < 3; ++i) g_you[i] = w.pos[i];
    g_shown[0].body.store(g_have_you ? local_entity : nullptr, std::memory_order_relaxed);

    static unsigned s_mine = 0;  // your own marks when the bodies' were last looked at: does this ground take marks at all
    const unsigned mine = g_shown[0].marks.load();
    for (int s = 1; s < bodies::kSlots; ++s) {
        Trail& t = g_trails[s];
        Shown& b = g_shown[s];
        if (now - t.noted > kGapMs) b.body.store(nullptr, std::memory_order_relaxed);
        if (t.near_m >= 30 && (b.marks || mine > s_mine + 10)) {
            selfcheck::Auto("partner-steps", b.marks > 0, "body %d walked %.0f m near you and made %u step mark(s) in the colour of other players, %u without a picture; you made %u",
                            s, t.near_m, b.marks.load(), b.bare.load(), mine - s_mine);
            t.near_m = 0, b.marks = 0, b.bare = 0, s_mine = mine;
        }
        if (t.piece_ms && (b.laid || now - t.piece_ms > 60000)) {
            if (b.laid || FromYou(t.piece_at) < kTrailWithin)
                selfcheck::Auto("partner-trail", b.laid > 0, "the game laid %u footprint(s) of body %d's walk, %.0f s after it got the path", b.laid.load(), s, (now - t.piece_ms) / 1000.0);
            t.piece_ms = 0;
        }
        if (g_scanned && b.laid && t.pieces && FromYou(t.piece_at) < 40) {
            selfcheck::Ask("footprints-scan", "You just scanned ground another player walked on. Do you see their footprints?");
            selfcheck::Ask("footprints-colour", "Are the other player's footprints another colour than your own?");
        }
    }
    g_scanned = false;

    // Why a worn character leaves no marks (test footprints): does the game make them without a picture, or make none?
    static unsigned long long s_log_ms = 0;
    static unsigned s_marks = 0, s_bare = 0;
    static int s_lines = 0;
    if (now - s_log_ms >= 60000) {
        s_log_ms = now;
        const unsigned bare = g_shown[0].bare.load();
        if (s_lines < 40 && (mine != s_marks || bare != s_bare)) {
            ++s_lines;
            LOG("[prints] your steps in 60 s, %s: %u mark(s) with a picture, %u without", castload::WornEntity() ? "wearing a character" : "as himself",
                mine - s_marks, bare - s_bare);
        }
        s_marks = mine, s_bare = bare;
    }
}

}  // namespace ds2coop::footprints
