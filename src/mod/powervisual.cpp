#include "mod/powerfx.hpp"
#include "mod/powervisual.hpp"

#include <windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "mod/bodies_logic.hpp"
#include "mod/castload.hpp"
#include "mod/game.hpp"
#include "mod/log.hpp"

namespace ds2coop::abilities::fx {
namespace {
constexpr int kLimit = 1024;
template<class T> T Read(const void* p, std::size_t offset) {
    T result{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + offset, &result, sizeof(result));
    return result;
}

using native::List;
using native::Collection;

// Which of a slot's effects: a jump's two ends show at once, as do a dive's; then what shows beside them (the puddle where she comes
// up), the pool where she stands under the ground, the overlay's try-out (slot 0) and the splashes along her way there.
enum Bank { first, landing, first_beside, landing_beside, pool, trial, splash, kBanks = splash + Splashes::kSplashes };
struct Channel {
    std::array<List, kLimit> lists{};
    void* active{};
    int index{};
    Time until{};
    std::uint8_t step{};
    game::WorldTransform pin{};  // where the effect stands in the world, whatever its owner does
    float scale{1};
    bool quiet{};
    Time seen_at{};  // when to look whether the game draws it
};
Channel channels[bodies::kSlots][kBanks];
struct Way {
    Splashes splashes;
    int looked{}, drawn{}, pools{};
    Time up_at{};  // when the splash of coming up shows, and where
    double up_pos[3]{};
};
Way ways[bodies::kSlots];
bool disabled{};

std::mutex g_try_lock;
std::vector<std::string> g_names;  // your costume's and Sam's effects, for the overlay
std::atomic<int> g_try{0}, g_tried{0};

struct Match {
    void* resource{};
    int index{}, count{};
    const char* name{};
    const char* source{};
    int rank{6};
};

void* EffectsOf(void* actor) {
    return actor && game::IsKindOf(actor, ".?AVEntity@@") ? Read<void*>(Read<void*>(actor, 0xD8), 0xB0) : nullptr;
}

// The coffin board's effects, tar and jumps among them, from its resource in a file the game keeps loaded: no board is
// needed. The game takes an entity's effects (0x33FFF0, 0x3410A1 in 1.10.89.0) from the list of its resource's parts at
// +0x48: the one with a list of effects at +0x20. Play reads only the pointer to that list, at +0x18 of what it is given.
struct {
    void* unused[3];
    void* entries;
} g_board_effects;
void* BoardEffects(void* local) {
    constexpr std::array<std::uint8_t, 16> kBoard{0x5F, 0x31, 0xED, 0x24, 0xBA, 0xD5, 0x47, 0x13, 0x82, 0x40, 0x3F, 0x33, 0x99, 0x3D, 0x64, 0xEF};
    static bool s_logged = false;
    g_board_effects.entries = nullptr;
    bool failed = false;
    void* resource = local ? castload::VehicleResource(local, kBoard, &failed) : nullptr;
    const int parts = Read<int>(resource, 0x48);
    auto* list = Read<char*>(resource, 0x50);
    for (int i = 0; list && i < parts && parts <= 256; ++i) {
        auto* part = Read<char*>(list, i * sizeof(void*));
        const int count = Read<int>(part, 0x20);
        if (!part || count <= 0 || count > kLimit) continue;
        auto* one = Read<void*>(Read<void*>(part, 0x28), 0);
        if (!one || (!game::IsClass(one, "ArtPartsEffectResource") && !game::IsClass(one, "ArtPartsEffectGroupResource"))) continue;
        g_board_effects.entries = part + 0x20;
        break;
    }
    if (!s_logged && (resource || failed)) {
        s_logged = true;
        LOG("[power-vfx] the coffin board's effects: %d, %s", Read<int>(g_board_effects.entries, 0),
            failed ? "its file cannot be had" : g_board_effects.entries ? "ready without a board" : "NOT found in its resource");
    }
    return g_board_effects.entries ? &g_board_effects : nullptr;
}

void Search(Match& best, Visual visual, void* resource, const char* source) {
    if (!best.rank || !resource) return;
    auto* entries = Read<void*>(resource, 0x18);
    const int count = Read<int>(entries, 0);
    auto* list = Read<void*>(entries, 8);
    if (!list || count <= 0 || count > kLimit) return;
    for (int i = 0; i < count && best.rank; ++i) {
        auto* item = Read<void*>(list, i * sizeof(void*));
        auto* text = Read<void*>(item, 0x20);
        if (!text) continue;
        for (int n = 0; n < best.rank && visual.names[n]; ++n) {
            const auto* name = visual.names[n];
            char label[48]{};
            const auto size = std::strlen(name) + 1;
            if (size > sizeof(label) || !game::ReadMemory(text, label, size) || std::memcmp(label, name, size)) continue;
            if (game::IsClass(item, "ArtPartsEffectResource") || game::IsClass(item, "ArtPartsEffectGroupResource"))
                best = {resource, i, count, name, source, n};
            break;
        }
    }
}

// These two entry points consume just the collection fields above. They
// dispatch the original resource (including groups) on the visible target.
bool Invoke(Collection* view, int index, bool play) {
    const auto& a = game::Get();
    __try {
        if (play) return reinterpret_cast<bool(__fastcall*)(Collection*, int, bool)>(a.effect_play_index)(view, index, true);
        reinterpret_cast<void(__fastcall*)(Collection*, int)>(a.effect_stop_index)(view, index);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        disabled = true;
        LOG("[power-vfx] native %s fault, disabled for this run", play ? "play" : "stop");
        return false;
    }
}

// Weak handles point at Component+0x20. An expired one becomes null. Do not
// pass a recycled actor or a component belonging to a different entity to Stop.
int Live(const List& list, void* target) {
    if (list.count < 0 || list.count > 128 || (list.count && !list.handles)) return -1;
    int live = 0;
    for (int i = 0; i < list.count; ++i) {
        const char* handle = nullptr;
        if (!game::ReadMemory(static_cast<const char*>(list.handles) + 32 * i, &handle, sizeof(handle))) return -1;
        if (!handle) continue;
        // Component owner is +0x48, relative to the weak target at +0x20.
        if (!target || Read<void*>(handle, 0x28) != target) return -1;
        ++live;
    }
    return live;
}

// The game draws no effect whose owner is hidden (0x3056DE, 0x306570 in 1.10.89.0: bit 8 at +0x34 of the owner's drawn half), so a
// dive sinks the worn character, it does not hide it. How many of the effect's parts are drawn: bit 8 at +0x8C of what the
// component's drawn half (+0x40) shows.
int Drawn(const List& list) {
    int drawn = 0;
    for (int i = 0; i < list.count; ++i) {
        auto* handle = Read<char*>(list.handles, 32 * i);
        auto* half = handle ? Read<char*>(handle, 0x20) : nullptr;
        if (!half) continue;
        const auto on = [&](int at) { return (Read<std::uint32_t>(Read<void*>(half, at), 0x8C) >> 8 & 1) != 0; };
        drawn += on(0x1D8) || on(0x248);
    }
    return drawn;
}

bool Stop(Channel& c, void* body, void* costume) {
    if (!c.active) return true;
    void* target = c.active == body || c.active == costume ? c.active : nullptr;
    if (target && !game::IsKindOf(target, ".?AVEntity@@")) target = nullptr;
    auto& list = c.lists[c.index];
    if (Live(list, target) < 0) return false; // wait for detached actor's weak refs to expire
    Collection view{target, nullptr, kLimit, kLimit, c.lists.data()};
    if (!Invoke(&view, c.index, false) || list.count) return false;
    c.active = nullptr;
    return true;
}

// The game's own world lock: with the byte at +0x194 set, an EffectComponent stands at the matrix at +0xF0 (three rows of
// axes, then the place) instead of its owner's place times its own offset at +0x70 (0x304120 in 1.10.89.0).
void PinOne(char* component, const game::WorldTransform& pin, float scale) {
    if (!game::IsClass(component, "EffectComponent")) return;
    const float* r = pin.rot;
    const auto own = Read<std::array<float, 16>>(component, 0x70);
    std::array<float, 16> world{};
    for (int row = 0; row < 4; ++row)
        for (int k = 0; k < 3; ++k) {
            const double v = double{own[row * 4]} * r[k] + double{own[row * 4 + 1]} * r[3 + k] + double{own[row * 4 + 2]} * r[6 + k];
            world[row * 4 + k] = static_cast<float>(row == 3 ? v + pin.pos[k] : v * scale);
        }
    world[15] = 1;
    const std::uint8_t on = 1;
    if (game::WriteMemory(component + 0xF0, world.data(), sizeof(world))) game::WriteMemory(component + 0x194, &on, 1);
}
void Pin(const Channel& c) {
    const auto& list = c.lists[c.index];
    if (Live(list, c.active) <= 0) return;
    for (int i = 0; i < list.count; ++i) {
        auto* handle = Read<char*>(list.handles, 32 * i);
        if (!handle) continue;
        PinOne(handle - 0x20, c.pin, c.scale);
    }
}

// The jump's effects: those of the game's own combat teleport, from a file loaded for them. The file, where the three are in it, how
// they are started and that only the trail has to be ended: from "Sam's Dooms - Teleportation and Tar transport" 1.0.7 by Osiyossmusic,
// with the author's permission: https://www.nexusmods.com/deathstranding2onthebeach/mods/123 (THIRD-PARTY-NOTICES.txt).
struct Warp {
    void *out{}, *in{}, *trail{};
};
Warp warp;  // empty until its file is in, and again when the game lets it go
bool warp_wanted{};
struct Trail {
    void *component{}, *target{};
    Time until{};
};
Trail trails[bodies::kSlots];

void LoadWarp(void* local) {
    constexpr std::array<std::uint8_t, 16> kFile{0x7E, 0x36, 0x46, 0x7D, 0x83, 0x52, 0x40, 0x90, 0x8C, 0x11, 0xD7, 0xF4, 0x8B, 0xF4, 0x97, 0x41};
    const auto& a = game::Get();
    if (!warp_wanted || !local || !a.effect_create || !a.effect_end) return;
    bool failed = false;
    static void* s_from = nullptr;
    void* resource = castload::ObjectInFile(local, kFile, ".?AVDSNeilCombatTeleportComponentResource@@", &failed);
    if (resource == s_from) return;
    s_from = resource;
    const auto effect = [&](std::size_t offset) -> void* {
        const int count = Read<int>(resource, offset);
        void* one = count > 0 && count < 16 ? Read<void*>(Read<void*>(resource, offset + 8), 0) : nullptr;
        return one && game::IsClass(one, "EffectComponentResource") ? one : nullptr;
    };
    warp = {effect(0x28), effect(0x38), effect(0x48)};
    LOG("[power-vfx] the jump's own effects: leave %s, land %s, trail %s", warp.out ? "ready" : "none", warp.in ? "ready" : "none",
        warp.trail ? "ready" : "none");
}

void* Costume(int slot) { return slot ? castload::DressedEntity(slot) : castload::WornEntity(); }

bool Start(int slot, Channel& c, void* body, const Visual& visual, Time now) {
    void* costume = Costume(slot);
    auto* target = costume ? costume : body;
    const auto* side = slot ? "peer" : "local";
    if (!game::IsKindOf(target, ".?AVEntity@@")) return false;
    if (!Stop(c, body, costume)) {
        LOG("[power-vfx] slot %d previous effect still attached, skipping", slot);
        return false;
    }
    Match match;
    Search(match, visual, EffectsOf(costume), "costume");
    Search(match, visual, EffectsOf(body), "body");
    if (slot) Search(match, visual, EffectsOf(game::LocalPlayerEntity()), "local Sam");
    Search(match, visual, BoardEffects(game::LocalPlayerEntity()), "coffin board");
    if (!match.resource) {
        LOG("[power-vfx] %s step %u no resident effect", side, unsigned(c.step));
        return false;
    }
    Collection view{target, match.resource, match.count, kLimit, c.lists.data()};
    c.active = target;
    c.index = match.index;
    const bool started = Invoke(&view, match.index, true);
    if (disabled) return false;
    Pin(c);
    c.seen_at = now + 700;
    const auto& list = c.lists[match.index];
    if (!c.quiet)
        LOG("[power-vfx] %s step %u slot %d %s[%d] %s -> %s, started %d live %d/%d, pinned at %.1f %.1f %.1f", side, unsigned(c.step), slot,
            match.source, match.index, match.name, costume ? "costume" : "body", int(started), Live(list, target), list.count,
            c.pin.pos[0], c.pin.pos[1], c.pin.pos[2]);
    return true;
}

void* Launch(void* target, void* effect) {
    if (!effect || disabled) return nullptr;
    __try {
        return reinterpret_cast<void*(__fastcall*)(void*, void*)>(game::Get().effect_create)(target, effect);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        disabled = true;
        LOG("[power-vfx] starting a jump effect faulted, disabled for this run");
        return nullptr;
    }
}

void EndTrail(Trail& t) {
    const Trail was = std::exchange(t, {});
    if (!was.component || disabled || !game::IsKindOf(was.target, ".?AVEntity@@") || !game::IsClass(was.component, "EffectComponent") ||
        Read<void*>(was.component, 0x48) != was.target) return;
    __try {
        reinterpret_cast<void(__fastcall*)(void*)>(game::Get().effect_end)(was.component);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        disabled = true;
        LOG("[power-vfx] ending a jump's trail faulted, disabled for this run");
    }
}

// Where she leaves the effect stays behind; where she lands it is hers, with the trail for a moment.
void Jump(int slot, void* body, bool landing_now, const double pos[3], Time now) {
    void* costume = Costume(slot);
    void* target = costume ? costume : body;
    if (!game::IsKindOf(target, ".?AVEntity@@")) return;
    void* made = Launch(target, landing_now ? warp.in : warp.out);
    game::WorldTransform pin{};
    if (made && !landing_now && game::GetWorldTransform(target, &pin)) {
        std::copy_n(pos, 3, pin.pos);
        PinOne(static_cast<char*>(made), pin, 1);
    }
    if (landing_now) {
        EndTrail(trails[slot]);
        trails[slot] = {Launch(target, warp.trail), target, now + kTrailMs};
    }
    LOG("[power-vfx] %s %s with the game's teleport effect: %s%s", slot ? "peer" : "local", landing_now ? "lands" : "leaves",
        made ? "started" : "NOT started", landing_now ? trails[slot].component ? ", trail started" : ", no trail" : "");
}

void Begin(int slot, int bank, void* body, std::uint8_t step, const Visual& visual, const double pos[3], Time now, bool quiet = false) {
    auto& c = channels[slot][bank];
    void* costume = Costume(slot);
    if (!game::GetWorldTransform(costume ? costume : body, &c.pin)) return;
    std::copy_n(pos, 3, c.pin.pos);
    c.step = step, c.until = now + visual.duration, c.quiet = quiet, c.scale = visual.scale;
    Start(slot, c, body, visual, now);
}

void Update(int slot, Channel& c, void* body, Time now) {
    void* costume = Costume(slot);
    if (now >= c.until || (c.active != costume && c.active != body)) {
        Stop(c, body, costume);
        return;
    }
    if (c.seen_at && now >= c.seen_at) {
        c.seen_at = 0;
        const auto& list = c.lists[c.index];
        const bool live = Live(list, c.active) >= 0;
        const int drawn = live ? Drawn(list) : 0;
        if (c.step == under) ++ways[slot].looked, ways[slot].drawn += drawn > 0;
        if (live && !c.quiet)
            LOG("[power-vfx] %s step %u: the game draws %d of %d parts%s", slot ? "peer" : "local", unsigned(c.step), drawn, list.count,
                game::EntityHiddenOverride(c.active) ? ", its holder is hidden" : "");
    }
}

// Under the ground: a splash stays where she was and fades there, the next one shows where she is. Standing still: a pool instead.
void Splash(int slot, void* body, Time now) {
    Splashes& s = ways[slot].splashes;
    game::WorldTransform t{};
    if (now >= s.until || !body || !game::GetWorldTransform(body, &t)) return;
    const Point me{t.pos[0], t.pos[1], t.pos[2]};
    if (s.Rests(now, me)) {
        ++ways[slot].pools;
        Visual still = kPuddle;
        still.duration = s.until - now;
        return Begin(slot, pool, body, under, still, t.pos, now);
    }
    if (!s.Due(now, me)) return;
    channels[slot][pool].until = now;
    Begin(slot, splash + s.count % Splashes::kSplashes, body, under, VisualFor(under), t.pos, now, s.count > 2);
    Play(slot ? slot : -1, under, t.pos, s.count > 2);
}

// The names on your costume and on Sam, and the one asked for in the overlay at your feet for 4 s.
void TickTrial(void* local, Time now) {
    const int asked = g_try.exchange(0);
    if (!asked || !local) return;
    std::vector<std::string> names;
    void* const lists[] = {EffectsOf(Costume(0)), EffectsOf(local), BoardEffects(local)};
    const char* const whose[] = {"the character's own", "Sam's", "the coffin board's"};
    for (int k = 0; k < 3; ++k) {
        auto* entries = Read<void*>(lists[k], 0x18);
        const int count = Read<int>(entries, 0);
        auto* list = Read<void*>(entries, 8);
        for (int i = 0; list && i < count && count <= kLimit; ++i) {
            char label[48]{};
            auto* text = Read<void*>(Read<void*>(list, i * sizeof(void*)), 0x20);
            if (!text || !game::ReadMemory(text, label, sizeof(label) - 1) || !label[0]) continue;
            if (std::find(names.begin(), names.end(), label) == names.end()) names.emplace_back(label);
        }
        if (lists[k]) LOG("[power-vfx] try-out: up to number %zu %s", names.size(), whose[k]);
    }
    static std::string s_name;  // the channel's visual points at it
    const int at = std::min<int>(asked, static_cast<int>(names.size()));
    if (at > 0) s_name = names[at - 1];
    {
        std::lock_guard<std::mutex> l(g_try_lock);
        g_names = std::move(names);
    }
    g_tried = at;
    game::WorldTransform t{};
    if (at <= 0 || !game::GetWorldTransform(local, &t)) return;
    LOG("[power-vfx] try-out %d: %s", at, s_name.c_str());
    Begin(0, trial, local, kSteps, Visual{{s_name.c_str()}, 4000}, t.pos, now);
}

bool Suspended() {
    const auto s = game::ReadGameState();
    return !s.known || s.loading || s.cutscene || game::PrivateRoom(s);
}
}  // namespace

bool WarpReady() { return !disabled && warp.out && warp.in; }

void Transition(int slot, void* body, std::uint8_t step, const double pos[3], Time now) {
    const auto& a = game::Get();
    if (disabled || slot < 0 || slot >= bodies::kSlots || !body || Suspended()) return;
    if (!a.effect_play_index || !a.effect_stop_index || game::GameBuild() == game::Build::unknown) {
        disabled = true;
        LOG("[power-vfx] unsupported build or missing playback functions, disabled");
        return;
    }
    const Point point{pos[0], pos[1], pos[2]};
    const bool jump = step == jump_out || step == jump_in;
    warp_wanted |= jump;
    if (jump && WarpReady()) return Jump(slot, body, step == jump_in, pos, now);
    const auto visual = VisualFor(step);
    if (!visual.duration || !point.Valid()) return;
    Way& way = ways[slot];
    if (step == under) {
        way = {};
        way.splashes.Begin(now, kUnderMs + 8000, point);  // until she is up; this long if that is lost
        return;
    }
    if (step == up) {
        if (way.splashes.count || way.pools)
            LOG("[power-vfx] %s under: %d splashes along her way, %d still pools, drawn %d of the %d looked at", slot ? "peer" : "local",
                way.splashes.count, way.pools, way.drawn, way.looked);
        channels[slot][pool].until = now;
        way.splashes = {};
        // The splash runs tar down her body as well: it waits until she is half out of the ground.
        way.up_at = now + kRiseMs / 2;
        std::copy_n(pos, 3, way.up_pos);
        return Begin(slot, landing_beside, body, step, kPuddle, pos, now);
    }
    Begin(slot, step == jump_in ? landing : first, body, step, visual, pos, now);
    if (step == jump_out) Begin(slot, first_beside, body, step, kBubbles, pos, now);
    if (step == jump_in) Begin(slot, landing_beside, body, step, kDust, pos, now);
}

void TickVisuals(void* local, Time now, bool jumper) {
    if (disabled) return;
    warp_wanted |= jumper;
    LoadWarp(local);
    for (auto& t : trails)
        if (t.component && now >= t.until) EndTrail(t);
    const bool suspended = Suspended();
    if (!suspended && local && Costume(0)) {  // so that they are ready at the first use; a partner's power asks for them itself
        static Time s_next = 0;
        if (now >= s_next) s_next = BoardEffects(local) ? now + 60000 : now;
    }
    if (!suspended) TickTrial(local, now);
    for (int slot = 0; slot < bodies::kSlots; ++slot) {
        void* body = slot ? game::BodyInSlot(slot) : local;
        for (auto& c : channels[slot]) {
            if (!c.active) continue;
            if (suspended) c.until = 0;  // defer engine calls while the world may be tearing down
            else Update(slot, c, body, now);
            if (disabled) return;
        }
        if (suspended) ways[slot] = {};  // its "up" is not shown either
        else Splash(slot, body, now);
        if (Way& w = ways[slot]; w.up_at && now >= w.up_at && body) {
            w.up_at = 0;
            Begin(slot, landing, body, up, VisualFor(up), w.up_pos, now);
        }
        if (disabled) return;
    }
}

void Try(int index) { g_try = std::max(index, 1); }
int Tried(std::string* name, int* count) {
    std::lock_guard<std::mutex> l(g_try_lock);
    const int at = g_tried;
    *count = static_cast<int>(g_names.size());
    *name = at > 0 && at <= *count ? g_names[at - 1] : "";
    return at;
}
}  // namespace ds2coop::abilities::fx
