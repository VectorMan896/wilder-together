#include "mod/featureprobe.hpp"

#include <cstring>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "mod/backpack.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/mute.hpp"
#include "mod/combatprobe.hpp"

namespace ds2coop::featureprobe {
namespace {

// EDSGameStateForScript, read from the exe's enum table (0x2DBF1D8; each value sits in the row before its name).
// Bits 0..63 are DSGameState +0x160 (GameState::lo), 64..127 +0x168 (hi). Unused values are null.
const char* const kStateNames[86] = {
    "TerminalOperation", "TerminalOperationSimple", "PauseMenu", "PrivateRoom", "BaggageSelect", "HandcuffDevice",
    "Cutscene", "CutsceneGameContentInvisible", "WeaponSelector", "Subspace", "KnotSpace", "StrideAreaEvent",
    "Result", "FastTravel", "GameOver", "Faint", "BossBattle", "AfterBeatBoss", "Annihilation", "Movie",
    "InGameCutscene", "InGameCutsceneContentInvisible", "InGameActing", "RelocateBaggage", "Loading", "HeartmanRoom",
    "Renovation", "Onsen", "Setup", "CallingRadio", "SystemPause", "AreaChanging", "DirectIntoPrivateRoom", "Night",
    "HiggsGuitarBattle", "AllowPathRecord", "MissionCancel", "EventsRestricted", "StayPrivateRoom",
    "RainShelterSkipTime", "WaitCloseLoadingScreen", "PlayerDied", "PlayerFainted", "HUDHideImmediately",
    "HUDHideFadeout", "SignboardMenu", "ExplosionObjectSuspendRequest", "ExplosionObjectRemoveRequest",
    "CanMoveCameraForInGameCutscene", "StaySubspace", "MemoriesOfCliff", "EndingStaffRole",
    "ExplosionObjectRemoveRequestForBeforeExplosion", "ExplosionObjectRemoveRequestForDetonatableState", "RaceMode",
    "VRTrainingFiringRangeMode", "AfterBeatBossForTimer", "InCombatCatcher", "InCombatBT",
    "EnemyIsNotSneakPhaseNearPlayerWithoutNotice", "InEnemyNotGiveupArea", "Nirvana", nullptr, nullptr,
    "ReviveFromGoldHunter", "IgnoreOnlineInfoLog", "IgnoreMenuTutorial", "WaitOnTitle", "IsAfterEnding",
    "VRTrainingMode", "VRTrainingRematchMode", "BikeBattleMode", "PseudoUnderWater", "TarFallRain",
    "InteractingUseLocation", nullptr, nullptr, "PhotoMode", "DrawbridgeSwitch", "RelivingLouMission",
    "HiggsBurntAction", "Avalanche", "ForceRadioHud", "TerminalOperationContentInvisible", "VRTrainingNeilBattle",
    "EnvironmentDamageAreaRemoveRequest"};

constexpr int kMaxStateLines = 1500, kMaxPerBit = 40, kMaxJumpLines = 200;
constexpr double kJumpMetres = 200.0;

bool g_have_state = false;
std::uint64_t g_lo = 0, g_hi = 0;
int g_state_lines = 0, g_per_bit[128] = {}, g_jump_lines = 0;
bool g_have_pos = false;
double g_pos[3] = {};

// ---- [sandstorm] ----
using QueryFn = bool(__fastcall*)();
int g_sandstorm = -1;  // unknown
unsigned long long g_sand_ms = 0;

bool QuerySandstorm(bool* out) {
    auto fn = reinterpret_cast<QueryFn>(game::Get().sandstorm_query);
    if (!fn) return false;
    __try {
        *out = fn();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ---- [decoy] ----
using CtorFn = void*(__fastcall*)(void* a, void* b);
CtorFn g_decoy = nullptr, g_stealth = nullptr;
std::atomic<int> g_decoy_lines{0};
std::atomic<unsigned> g_made[2];
const char* const kKinds[2] = {"decoy hologram", "stealth hologram"};

void NoteMade(int kind) {
    const unsigned n = g_made[kind].fetch_add(1) + 1;
    if (g_decoy_lines.fetch_add(1) < 300) LOG("[decoy] a %s device was made (%u this run)", kKinds[kind], n);
}
void* __fastcall DecoyDetour(void* a, void* b) { return NoteMade(0), g_decoy(a, b); }
void* __fastcall StealthDetour(void* a, void* b) { return NoteMade(1), g_stealth(a, b); }

// ---- watch points: [act] player actions (#55, #57), [blood] (#56), [flood] (#52), [fire] (#51), [wind] (#54) ----
// Each hook calls the game first (its arguments untouched), then notes the call. A watch logs at most once per its
// gap (so a per-frame function shows when it starts again), with its call count; 60 lines per watch.
struct Watch {
    const char* tag;
    const char* what;
    unsigned gap_ms;
    bool show_class;  // log the class of the first argument (the object the function works on)
    std::atomic<unsigned long long> last{0};
    std::atomic<unsigned> calls{0};
    std::atomic<int> lines{0};
};
Watch g_watch[] = {
    {"act", "you began a martial-arts strike (DSPlayerMartialArtsStrikeState)", 1000, false},
    {"act", "you began a martial-arts kick (DSPlayerMartialArtsKickState)", 1000, false},
    {"act", "you began a martial-arts throw (DSPlayerMartialArtsThrowState)", 1000, false},
    {"act", "you began a grab-and-throw (DSPlayerInteractiveMartialArtsThrowState)", 1000, false},
    {"act", "the AED revive began (DSPlayerAedReviveState)", 1000, false},
    {"act", "a rescue began (DSPlayerInteractiveRescueState)", 1000, false},
    {"act", "the death state began (DSPlayerDeathState)", 1000, false},
    {"act", "a drag began (DSPlayerInteractiveDragState)", 1000, false},
    {"blood", "a blood-grenade explosive was made (DSBloodExplosiveBehaviorComponent)", 1000, false},
    {"flood", "a structure flooding check ran (builds MsgDSConstructionFlooding)", 10000, true},
    {"fire", "a damage area dealt damage (MsgDamageAreaDealtDamage)", 5000, true},
    {"fire", "a burning-gimmick shader was made (DSGimmickBurningShaderComponent)", 5000, false},
    {"wind", "a wind volume was made (DSWindVolume)", 5000, false},
    {"players", "the player manager added a player", 0, true},
    {"players", "the player manager removed a player", 0, true},
};
enum { kStrike, kKick, kThrow, kGrabThrow, kAed, kRescue, kDeath, kDrag, kBlood, kFlood, kFire, kBurn, kWind, kAddPlayer, kRemovePlayer, kWatches };
static_assert(sizeof(g_watch) / sizeof(g_watch[0]) == kWatches);

void Note(int i, void* first) {
    Watch& w = g_watch[i];
    const unsigned n = w.calls.fetch_add(1) + 1;
    const unsigned long long now = GetTickCount64(), prev = w.last.exchange(now);
    if (prev && now - prev < w.gap_ms) return;
    if (w.lines.fetch_add(1) >= 60) return;
    if (i >= kAed && i <= kDrag && n <= 12) {
        // Identify the native transition leading to recovery. Keep only game RVAs.
        void* frames[14]{};
        const auto count = RtlCaptureStackBackTrace(1, 14, frames, nullptr);
        const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
        char stack[192]{};
        int used = 0;
        for (unsigned j = 0; j < count; ++j) {
            const auto rva = reinterpret_cast<std::uintptr_t>(frames[j]) - base;
            if (rva < nt->OptionalHeader.SizeOfImage)
                used += std::snprintf(stack + used, sizeof(stack) - used, " %X", static_cast<unsigned>(rva));
        }
        LOG("[revive] %s, game caller RVAs%s", w.what, stack);
    }
    if (i == kAddPlayer || i == kRemovePlayer) {
        // +0x1B1 / +0x1B2: PlayerGame's "local" flags (both clear: the engine counts it as a remote player)
        std::uint8_t f[2] = {0xFF, 0xFF};
        game::ReadMemory(static_cast<char*>(first) + 0x1B1, f, 2);
        LOG("[players] %s: %s %p, +0x1B1 %u +0x1B2 %u%s (call %u)", w.what, game::ClassName(first), first, f[0], f[1],
            first == game::LocalPlayer() ? " (your player)" : "", n);
    } else if (w.show_class) LOG("[%s] %s: %s at %p (call %u)", w.tag, w.what, game::ClassName(first), first, n);
    else LOG("[%s] %s (call %u, object %p)", w.tag, w.what, n, first);
}

using Fn4 = void*(__fastcall*)(void*, void*, void*, void*);
Fn4 g_orig[kWatches] = {};
template <int I>
void* __fastcall WatchDetour(void* a, void* b, void* c, void* d) {
    void* r = g_orig[I](a, b, c, d);  // the game first: its arguments (and any float ones) are untouched
    if constexpr (I <= kGrabThrow) combatprobe::Melee(g_watch[I].what, a);
    Note(I, (I == kBlood || I == kBurn || I == kWind || I == kAddPlayer || I == kRemovePlayer) ? b : a);  // object second
    return r;
}

void Where(char* out, std::size_t size) {
    if (g_have_pos) std::snprintf(out, size, "you at %.0f %.0f %.0f", g_pos[0], g_pos[1], g_pos[2]);
    else std::snprintf(out, size, "your position not known");
}

void StateTick(const game::GameState& gs) {
    if (!gs.known) return;
    if (!g_have_state) {
        g_have_state = true, g_lo = gs.lo, g_hi = gs.hi;
        return;
    }
    const std::uint64_t dlo = gs.lo ^ g_lo, dhi = gs.hi ^ g_hi;
    if (!dlo && !dhi) return;
    char where[80];
    Where(where, sizeof(where));
    for (int b = 0; b < 128; ++b) {
        const bool was = b < 64 ? (g_lo >> b) & 1 : (g_hi >> (b - 64)) & 1;
        const bool now = b < 64 ? (gs.lo >> b) & 1 : (gs.hi >> (b - 64)) & 1;
        if (was == now || g_state_lines >= kMaxStateLines || g_per_bit[b] >= kMaxPerBit) continue;
        ++g_state_lines, ++g_per_bit[b];
        const char* name = b < 86 ? kStateNames[b] : nullptr;
        if (name) LOG("[state] %s %s; %s", name, now ? "on" : "off", where);
        else LOG("[state] bit %d %s; %s", b, now ? "on" : "off", where);
    }
    g_lo = gs.lo, g_hi = gs.hi;
}

void JumpTick(void* entity) {
    game::WorldTransform t{};
    if (!entity || !game::GetWorldTransform(entity, &t)) return;
    if (g_have_pos) {
        const double dx = t.pos[0] - g_pos[0], dy = t.pos[1] - g_pos[1], dz = t.pos[2] - g_pos[2];
        const double d = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (d > kJumpMetres && g_jump_lines < kMaxJumpLines) {
            ++g_jump_lines;
            LOG("[state] you moved %.0f m at once: from %.0f %.0f %.0f to %.0f %.0f %.0f", d, g_pos[0], g_pos[1],
                g_pos[2], t.pos[0], t.pos[1], t.pos[2]);
        }
    }
    g_have_pos = true;
    for (int k = 0; k < 3; ++k) g_pos[k] = t.pos[k];
}

void SandTick(unsigned long long now) {
    if (now - g_sand_ms < 2000) return;
    g_sand_ms = now;
    bool in = false;
    if (!QuerySandstorm(&in) || static_cast<int>(in) == g_sandstorm) return;
    if (g_sandstorm != -1 || in) {
        char where[80];
        Where(where, sizeof(where));
        LOG("[sandstorm] your world %s sandstorm weather; %s", in ? "is now in" : "is out of", where);
    }
    g_sandstorm = in;
}

// #47, log only: the chiral creatures that are on you, up to 8 entities in a list of their own; +0xF0 of the component is the
// number of its state, in the order its init (0xF9D630) makes them.
void CreatureTick(void* player, unsigned long long now) {
    static const char* const kStates[] = {"none", "idle", "follows", "sticks to the camera", "sticks to you", "climbs up you",
                                          "clings to you", "on your head", "on your face", "shaken off"};
    static unsigned long long s_ms = 0;
    static int s_logs = 0;
    static std::map<void*, std::uint8_t> s_on;
    const char* code = static_cast<const char*>(game::Get().player_creatures);
    if (!player || !code || now - s_ms < 200) return;
    s_ms = now;
    std::int32_t rel = 0, count = 0;
    const char* list = nullptr;
    if (!game::ReadMemory(code + 17, &rel, sizeof(rel)) || !game::ReadMemory(code + 21 + rel, &list, sizeof(list)) || !list ||
        !game::ReadMemory(list + 0x310, &count, sizeof(count)) || count < 0 || count > 8)
        return;
    std::map<void*, std::uint8_t> on;
    for (int i = 0; i < count; ++i) {
        void* e = nullptr;
        std::uint8_t state = 0;
        if (!game::ReadMemory(list + 0x2D0 + i * 8, &e, sizeof(e)) || !e) continue;
        const char* comp = static_cast<const char*>(game::FindComponent(e, "DSPlayerChiralCreatureComponent"));
        if (comp && game::ReadMemory(comp + 0xF0, &state, sizeof(state)) && state < std::size(kStates)) on[e] = state;
    }
    for (const auto& [e, state] : on)
        if (const auto was = s_on.find(e); (was == s_on.end() || was->second != state) && s_logs++ < 400)
            LOG("[creature] %p on you: %s -> %s (%d in all)", e, was == s_on.end() ? "new" : kStates[was->second], kStates[state], count);
    for (const auto& [e, state] : s_on)
        if (!on.contains(e) && s_logs++ < 400) LOG("[creature] %p on you: %s -> gone (%d left)", e, kStates[state], count);
    s_on.swap(on);
}

// #47, log only: the creatures of the world, a swarm or a single one, each an entity with one of these.
std::vector<void*> g_swarms;
bool IsSwarm(void* e) { return game::FindComponent(e, "DSChiralCreatureComponent") || game::FindComponent(e, "DSSingleChiralCreatureComponent"); }

void SwarmTick(void* player, bool loading, unsigned long long now) {
    static bool s_loading = false, s_near = false;
    static unsigned long long s_ms = 0;
    static int s_logs = 0;
    if (loading && !s_loading) g_swarms.clear();  // the load frees them
    s_loading = loading;
    game::WorldTransform me{}, t{};
    if (!player || loading || now - s_ms < 10000 || s_logs >= 400 || !game::GetWorldTransform(player, &me)) return;
    s_ms = now;
    std::erase_if(g_swarms, [](void* e) { return !game::IsKindOf(e, ".?AVEntity@@") || !IsSwarm(e); });
    std::vector<std::pair<double, std::string>> near_you;
    for (void* e : g_swarms) {
        if (!game::GetWorldTransform(e, &t)) continue;
        const double d = std::hypot(t.pos[0] - me.pos[0], t.pos[1] - me.pos[1], t.pos[2] - me.pos[2]);
        if (d > 80) continue;
        char b[96];
        std::snprintf(b, sizeof(b), "; %s at %.0f %.0f %.0f, %s", game::FindComponent(e, "DSChiralCreatureComponent") ? "swarm" : "single", t.pos[0], t.pos[1], t.pos[2],
                      game::EntityVisible(e) ? "shown" : "not shown");
        near_you.push_back({d, b});
    }
    if (near_you.empty() && !s_near) return;
    s_near = !near_you.empty();
    std::sort(near_you.begin(), near_you.end());
    std::string s;
    for (std::size_t i = 0; i < near_you.size() && i < 10; ++i) s += near_you[i].second;
    ++s_logs;
    LOG("[swarm] %zu within 80 m of you at %.0f %.0f %.0f (%zu in the world)%s", near_you.size(), me.pos[0], me.pos[1], me.pos[2], g_swarms.size(), s.c_str());
}

}  // namespace

void NoteEntity(void* entity) {
    if (IsSwarm(entity) && g_swarms.size() < 1024 && std::find(g_swarms.begin(), g_swarms.end(), entity) == g_swarms.end()) g_swarms.push_back(entity);
}

void Install() {
    const auto& a = game::Get();
    int n = 0;
    n += a.decoy_holo_ctor && hooks::Create("decoy_holo_ctor", reinterpret_cast<CtorFn>(a.decoy_holo_ctor), &DecoyDetour, &g_decoy);
    n += a.stealth_holo_ctor && hooks::Create("stealth_holo_ctor", reinterpret_cast<CtorFn>(a.stealth_holo_ctor), &StealthDetour, &g_stealth);
    LOG("[decoy] %d of 2 hologram device hooks made; [sandstorm] query %s", n, a.sandstorm_query ? "found" : "missing");
    struct { int i; void* target; } const watch[] = {
        {kStrike, a.act_strike}, {kKick, a.act_kick}, {kThrow, a.act_throw}, {kGrabThrow, a.act_grab_throw},
        {kAed, a.act_aed_revive}, {kRescue, a.act_rescue}, {kDeath, a.act_death}, {kDrag, a.act_drag},
        {kBlood, a.blood_explosive_ctor}, {kFlood, a.flooding_check}, {kFire, a.damage_area_deal},
        {kBurn, a.burning_shader_ctor}, {kWind, a.wind_volume_ctor}, {kAddPlayer, a.player_manager_add},
        {kRemovePlayer, a.player_manager_remove}};
    Fn4 const detours[kWatches] = {&WatchDetour<0>, &WatchDetour<1>, &WatchDetour<2>,  &WatchDetour<3>,  &WatchDetour<4>,
                                   &WatchDetour<5>, &WatchDetour<6>, &WatchDetour<7>,  &WatchDetour<8>,  &WatchDetour<9>,
                                   &WatchDetour<10>, &WatchDetour<11>, &WatchDetour<12>, &WatchDetour<13>,
                                   &WatchDetour<14>};
    int made = 0;
    for (const auto& w : watch)
        made += w.target && hooks::Create(g_watch[w.i].tag, w.target, detours[w.i], &g_orig[w.i]);
    LOG("[act] %d of %d watch hooks made (actions, blood, flood, fire, wind, players)", made, static_cast<int>(kWatches));
}

// The gear wheel (state bit 8, WeaponSelector): your inventory and equipment manager when it opens and when it closes;
// every field that changed in between is logged (what an equip, unequip, drop or place wrote). The owner, 2026-12-14:
// "track what happens in code when a button is being pressed" (the wheel misreads your gear with partner bodies).
void WheelTick(void* local_entity, const game::GameState& gs, unsigned long long now) {
    // The wheel writes nothing while it is open: an equip lands ~0.25 s after it closes (solo test 2026-12-14 14:32,
    // inventory entry +0xC time, +0x14 0x10000, +0x18C0 a counter). So the second snapshot is 1.5 s after closing.
    static game::GearSnapshot s_open, s_close;
    static bool s_was = false;
    static unsigned long long s_due = 0;
    static int s_uses = 0;
    if (!gs.known || !local_entity) return;
    const bool open = (gs.lo >> 8) & 1;
    if (s_due && now >= s_due && !open) {
        s_due = 0;
        game::TakeGearSnapshot(local_entity, &s_close);
        char what[48];
        std::snprintf(what, sizeof(what), "gear wheel use %d", s_uses);
        const int n = game::GearDiff(s_open, s_close, what, 40);
        LOG("[gear] gear wheel use %d: %d field(s) of your inventory / equipment manager changed (open to 1.5 s after "
            "closing)", s_uses, n);
    }
    if (open == s_was) return;
    s_was = open;
    if (open) {
        game::LogWheelPages("open");
        if (!s_due) game::TakeGearSnapshot(local_entity, &s_open);
        return;
    }
    if (s_uses < 60) ++s_uses, s_due = now + 1500;
}

// Every second: fields of your inventory / equipment manager that went from zero to non-zero or back (a cooldown or a
// timer starting or ending, an item set or cleared). The owner, 2026-12-14: a guest's use starts YOUR cooldown timer
// (without blocking you), so the partners' copies feed into your gear; these lines, with their times, say which field.
// Fields that flip every second (running values) are muted after 3 flips.
void GearFlipTick(void* local_entity, unsigned long long now) {
    static game::GearSnapshot s_snap[2];
    static int s_cur = -1;
    static unsigned long long s_ms = 0;
    static int s_lines = 0;
    static std::uint8_t s_flips[(0x2000 + 0xD00) / 8] = {};
    if (!local_entity || s_lines >= 300 || now - s_ms < 1000) return;
    s_ms = now;
    const int next = s_cur < 0 ? 0 : 1 - s_cur;
    game::TakeGearSnapshot(local_entity, &s_snap[next]);
    if (s_cur >= 0) {
        const game::GearSnapshot& a = s_snap[s_cur];
        const game::GearSnapshot& b = s_snap[next];
        const struct {
            const char* name;
            bool ok;
            const std::uint8_t *x, *y;
            std::size_t size, base;
        } parts[2] = {{"inventory", a.inv_ok && b.inv_ok && a.inv == b.inv, a.inv_bytes, b.inv_bytes, sizeof(a.inv_bytes), 0},
                      {"equipment manager", a.eqm_ok && b.eqm_ok && a.eqm == b.eqm, a.eqm_bytes, b.eqm_bytes,
                       sizeof(a.eqm_bytes), 0x2000 / 8}};
        for (const auto& part : parts) {
            if (!part.ok) continue;
            for (std::size_t off = 0; off + 4 <= part.size && s_lines < 300; off += 4) {
                std::uint32_t x, y;
                std::memcpy(&x, part.x + off, 4);
                std::memcpy(&y, part.y + off, 4);
                if ((x == 0) == (y == 0)) continue;
                std::uint8_t& flips = s_flips[part.base + off / 8];
                if (flips >= 3) continue;
                ++flips, ++s_lines;
                LOG("[gear] your %s +0x%zX %s: %08X -> %08X", part.name, off, y ? "set" : "cleared", x, y);
            }
        }
    }
    s_cur = next;
}

void Tick(void* local_entity, unsigned long long now) {
    JumpTick(local_entity);
    const game::GameState gs = game::ReadGameState();
    StateTick(gs);
    WheelTick(local_entity, gs, now);
    GearFlipTick(local_entity, now);
    if (local_entity) SandTick(now);
    CreatureTick(local_entity, now);
    game::LogBackpackPlace(local_entity, now);
    SwarmTick(local_entity, gs.loading, now);
    if (local_entity) game::HurtTick(local_entity, now);
}

}  // namespace ds2coop::featureprobe
