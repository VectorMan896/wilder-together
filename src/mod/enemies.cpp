// Includes code from Stranded Together 2 by TrollTaylor, https://github.com/TrollTaylor/stranded-together-2
// Copyright (C) 2026 TrollTaylor and contributors, GPL-3.0. Used here, changed for this mod: a BT's kept name and its deadly hit (KillBt, SpawnGuid), boss areas by name (AreaTick, StartArea), the suspend check (BossProbeTick). Details: THIRD-PARTY-NOTICES.txt.
#include "mod/enemies.hpp"
#include "mod/enemy_rules.hpp"
#include "mod/perks.hpp"
#include <atomic>
#include "mod/mule_hit.hpp"
#include <fstream>
#include <iterator>

#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <limits>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "mod/castload.hpp"
#include "mod/bodies_logic.hpp"
#include "mod/boss_rules.hpp"
#include "mod/bossaim.hpp"
#include "mod/decoys.hpp"
#include "mod/edition.hpp"
#include "mod/feed.hpp"
#include "mod/files.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/mech_rules.hpp"
#include "mod/mirror.hpp"
#include "mod/selfcheck.hpp"
#include "mod/session.hpp"
#include "mod/specials.hpp"
#include "mod/swarmtargets.hpp"
#include "mod/weapons.hpp"
#include "net/boss.hpp"
#include "net/enemies.hpp"

namespace ds2coop::enemies {

namespace {

// Layouts: docs/re/enemy-sync-spec.md sections 3, 4.1, 6 and 8.
constexpr std::size_t kCpCount = 0x128, kCpArray = 0x130;               // manager: CP entries
constexpr std::size_t kCpId = 0x08, kCpEntity = 0x88, kCpSavedPhase = 0xA8, kCpUuid = 0xD0, kCpComp = 0x100;
constexpr std::size_t kCompPhase = 0x110, kCompMembers = 0xD0, kCompExtinct = 0xFC8;
constexpr std::size_t kMuleCount = 0x180, kMuleArray = 0x188, kMuleSize = 0x1E0, kMuleEntity = 0x88;
constexpr std::size_t kLowContentId = 0x5C, kLowLocator = 0x60, kLocatorUuid = 0x10;
constexpr std::size_t kDmgEntity = 0x50, kDmgGauges = 0x168, kInfoDefeated = 0xFA, kInfoAttack = 0xA8,
                      kInfoAttacker = 0xB0, kEntityId = 0x320;
constexpr double kNear = 300.0;  // MULEs logged within this distance of you
const char* const kPhases[] = {"Normal", "PreCaution", "Caution", "Evasion", "Alert"};
const char* const kDefeats[] = {"Dead", "Faint", "Sleep", "Restrained", "none"};

using DefeatFn = void(__fastcall*)(void* comp, void* info);
DefeatFn g_defeat = nullptr;
bool g_on = false;

struct Gauges {
    std::uint8_t flags[4];
    float cur[4], max[4];
};

// The DSDamageInfo copied from a real knock-out (the ctor 0xBAC880 writes up to +0xFC; +0x11A is a flag): a template
// for applying a partner's knock-out here (M1b), so the game's own reaction gets a record the game made.
constexpr std::size_t kInfoCopy = 0x140;

struct Defeat {
    ULONGLONG since_ms;
    void* entity;
    void* comp;
    std::uint64_t entity_id, attacker;
    std::uint32_t attack, thread;
    Gauges before, after;
    bool ok_before, ok_after;
    bool have_info;
    std::uint8_t info[kInfoCopy];
};
SRWLOCK g_ring_lock = SRWLOCK_INIT;
Defeat g_ring[64];
unsigned g_ring_n = 0, g_ring_lost = 0;  // under g_ring_lock

bool ReadGauges(void* comp, Gauges* g) {
    __try {
        const char* b = *reinterpret_cast<char* const*>(static_cast<char*>(comp) + kDmgGauges);
        if (!b) return false;
        for (int i = 0; i < 4; ++i) {
            g->flags[i] = *reinterpret_cast<const std::uint8_t*>(b + 0x28 + 0x28 * i);
            g->cur[i] = *reinterpret_cast<const float*>(b + 0x34 + 0x28 * i);
            g->max[i] = *reinterpret_cast<const float*>(b + 0x38 + 0x28 * i);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The hit's facts, read before the original runs. False if it did not defeat (or could not be read).
bool ReadHit(void* comp, void* info, Defeat* d) {
    __try {
        if (!*(static_cast<std::uint8_t*>(info) + kInfoDefeated)) return false;
        d->comp = comp;
        d->entity = *reinterpret_cast<void**>(static_cast<char*>(comp) + kDmgEntity);
        d->entity_id = d->entity ? *reinterpret_cast<std::uint64_t*>(static_cast<char*>(d->entity) + kEntityId) : 0;
        d->attacker = *reinterpret_cast<std::uint64_t*>(static_cast<char*>(info) + kInfoAttacker);
        d->attack = *reinterpret_cast<std::uint32_t*>(static_cast<char*>(info) + kInfoAttack);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Records only (it may run on a job thread): no game calls, no allocation, no log.
void __fastcall DefeatDetour(void* comp, void* info) {
    Defeat d{};
    d.since_ms = GetTickCount64();
    const bool hit = g_on && comp && info && ReadHit(comp, info, &d);
    if (hit) {
        d.ok_before = ReadGauges(comp, &d.before);
        d.have_info = game::ReadMemory(info, d.info, kInfoCopy);  // before the call: as the game built it
    }
    g_defeat(comp, info);
    if (!hit) return;
    d.ok_after = ReadGauges(comp, &d.after);
    d.thread = GetCurrentThreadId();
    AcquireSRWLockExclusive(&g_ring_lock);
    if (g_ring_n < 64) g_ring[g_ring_n++] = d;
    else ++g_ring_lost;
    ReleaseSRWLockExclusive(&g_ring_lock);
}

template <class T>
T Rd(const void* base, std::size_t off) {
    T v{};
    if (base) game::ReadMemory(static_cast<const char*>(base) + off, &v, sizeof(v));
    return v;
}

std::string Hex(const void* p, std::size_t n) {
    unsigned char b[32] = {};
    if (n > sizeof(b) || !game::ReadMemory(p, b, n)) return "?";
    std::string s;
    char x[3];
    for (std::size_t i = 0; i < n; ++i) {
        std::snprintf(x, sizeof(x), "%02x", b[i]);
        s += x;
    }
    return s;
}

// The entity's first component whose class name contains `part` (e.g. "LowComponent").
void* ComponentLike(void* entity, const char* part) {
    const std::uint32_t n = Rd<std::uint32_t>(entity, 0xA0);
    const char* comps = Rd<const char*>(entity, 0xA8);
    for (std::uint32_t i = 0; comps && i < n && i < 256; ++i) {
        void* c = Rd<void*>(comps, std::size_t{i} * 8);
        if (c && std::strstr(game::ClassName(c), part)) return c;
    }
    return nullptr;
}

struct Who {
    std::string cls, low_cls, uuid = "-", cid = "-";
    bool have_pos = false;
    double pos[3] = {};
    // The same identity as raw values, for the enemy report (net/enemies.hpp).
    std::array<std::uint8_t, 16> uuid_raw{};
    bool has_uuid = false;
    std::uint32_t cid_raw = 0;
    bool has_cid = false;
};

// A BT's own name, the same in every world (to be proven between two saves: docs/re/bt-sync.md). The place, entity+0x288, was
// found by TrollTaylor (Stranded Together 2, GPL-3.0). False for another entity, or without one.
bool SpawnGuid(void* entity, std::array<std::uint8_t, 16>* out) {
    const auto kind = Rd<std::uint64_t>(entity, kEntityId) >> 56;
    if (kind != 5 && kind != 6) return false;  // catchers, floating BTs
    return game::ReadMemory(static_cast<char*>(entity) + 0x288, out->data(), 16) && *out != std::array<std::uint8_t, 16>{};
}

// The enemy's spawn identity (its Low component's locator GGUUID and content id) and where it stands.
Who Identify(void* entity) {
    Who w;
    w.cls = game::ClassName(entity);
    if (void* low = ComponentLike(entity, "LowComponent")) {
        w.low_cls = game::ClassName(low);
        char b[16];
        w.cid_raw = Rd<std::uint32_t>(low, kLowContentId);
        w.has_cid = true;
        std::snprintf(b, sizeof(b), "%08X", w.cid_raw);
        w.cid = b;
        if (void* loc = Rd<void*>(low, kLowLocator)) {
            w.uuid = Hex(static_cast<char*>(loc) + kLocatorUuid, 16);
            w.has_uuid = w.uuid != "?" &&
                         game::ReadMemory(static_cast<char*>(loc) + kLocatorUuid, w.uuid_raw.data(), w.uuid_raw.size());
        }
    } else {
        w.low_cls = "(no Low component)";
        if (SpawnGuid(entity, &w.uuid_raw)) w.has_uuid = true, w.uuid = Hex(w.uuid_raw.data(), 16);
    }
    game::WorldTransform t{};
    if (game::GetWorldTransform(entity, &t)) {
        w.have_pos = true;
        for (int i = 0; i < 3; ++i) w.pos[i] = t.pos[i];
    }
    return w;
}

std::string GaugeText(const Gauges& g) {
    static const char* const names[] = {"life", "faint", "sleep", "restrain"};
    std::string s;
    char b[64];
    for (int i = 0; i < 4; ++i) {
        if (!(g.flags[i] & 1)) continue;
        std::snprintf(b, sizeof(b), "%s%s %.0f/%.0f", s.empty() ? "" : ", ", names[i], g.cur[i], g.max[i]);
        s += b;
    }
    return s.empty() ? "no gauges" : s;
}

int DefeatType(const Gauges& g) {  // as npc_defeat_type 0x18A15D0: the first present gauge at 0
    for (int i = 0; i < 4; ++i)
        if ((g.flags[i] & 1) && g.cur[i] <= 0) return i;
    return 4;
}

double Dist(const double* a, const double* b) { return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]); }

std::string HexBytes(const std::uint8_t* b, std::size_t n);  // below
bool g_cutscene_now = false;  // this game is in a cutscene (Tick)

// ---- M1b: a partner's knock-out applied here (enemy_sync=1; docs/re/enemy-sync-spec.md 6.3 (a)+(b)) ----
bool g_outcomes = false;               // the ini's enemy_sync; turned off by a fault
bool g_camp_alert = false;             // the ini's enemy_sync (camp alerts); turned off by a fault
std::uint8_t g_tmpl[kInfoCopy] = {};   // the newest local MULE knock-out's DSDamageInfo
bool g_have_tmpl = false;
std::unordered_set<std::string> g_applied;  // uuids applied this game run (each once)
unsigned g_applied_n = 0;

std::uint64_t ImageBase() { return reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)); }
std::uint32_t BuildStamp() {  // the game exe's PE timestamp
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(ImageBase());
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const char*>(dos) + dos->e_lfanew);
    return nt->FileHeader.TimeDateStamp;
}
std::wstring HitFile() { return files::Path(L"ds2coop-mule-hit.bin"); }  // shared by every copy of the game on this PC
bool g_tmpl_saved = false;

void SaveTemplate() {
    const std::wstring f = HitFile();
    if (g_tmpl_saved) return;
    g_tmpl_saved = true;
    const auto bytes = EncodeHit(std::span<const std::uint8_t>(g_tmpl, kInfoCopy), BuildStamp());
    const std::wstring tmp = f + L".tmp";
    {
        std::ofstream o(tmp, std::ios::binary | std::ios::trunc);
        o.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        if (!o) return void(LOG("[enemy] outcomes: the MULE hit template could not be written in the ds2coop folder"));
    }
    if (!MoveFileExW(tmp.c_str(), f.c_str(), MOVEFILE_REPLACE_EXISTING))
        LOG("[enemy] outcomes: the MULE hit template could not be written in the ds2coop folder");
    else
        LOG("[enemy] outcomes: the MULE hit template kept in the ds2coop folder (ds2coop-mule-hit.bin): later runs and other "
            "copies on this PC replay partners' knock-outs without one of their own first");
}

void LoadTemplate() {
    const std::wstring f = HitFile();
    std::ifstream i(f, std::ios::binary);
    if (!i) return;
    const std::vector<std::uint8_t> file((std::istreambuf_iterator<char>(i)), std::istreambuf_iterator<char>());
    if (!DecodeHit(file, BuildStamp(), std::span<std::uint8_t>(g_tmpl, kInfoCopy))) {
        LOG("[enemy] outcomes: ds2coop-mule-hit.bin is from another game build or damaged: not used (your first "
            "MULE knock-out makes a new one)");
        return;
    }
    g_have_tmpl = g_tmpl_saved = true;
    LOG("[enemy] outcomes: MULE hit template loaded from the ds2coop folder: partners' knock-outs apply from the start");
}

// A local knock-out of a MULE (game thread, from DrainDefeats): its damage record becomes the template.
void KeepTemplate(const Defeat& d, const std::string& entity_cls, const char* damage_cls) {
    if (!d.have_info || !damage_cls || !std::strstr(damage_cls, "Bandit")) return;
    std::memcpy(g_tmpl, d.info, kInfoCopy);
    ClearHeapAddresses(std::span<std::uint8_t>(g_tmpl, kInfoCopy), ImageBase(), 0x8000000);
    if (!g_have_tmpl && g_outcomes)
        LOG("[enemy] outcomes: a damage record kept from your own knock-out (%s, %s): partners' knock-outs can be "
            "applied here now", entity_cls.c_str(), damage_cls);
    g_have_tmpl = true;
    if (g_outcomes) SaveTemplate();
}

// The damage components a partner's knock-out was queued on (ApplyOutcome), until the game ran it: its defeat then
// comes through DefeatDetour like a local one, and DrainDefeats leaves it out of this game's report (no echo).
struct Queued {
    unsigned long long ms;  // when given
    int player;
    net::EnemyDefeat d;
    bool expired = false;
};
std::unordered_map<void*, Queued> g_queued;  // component -> the knock-out given to it
// Retry unavailable targets only until the original event deadline.
struct Pending {
    int player;
    net::EnemyDefeat d;
};
std::vector<Pending> g_pending;
void AddPending(int player, const net::EnemyDefeat& d) {
    if (!(d.flags & net::EnemyDefeat::kHasUuid) || d.family != net::EnemyFamily::mule) return;
    for (const Pending& x : g_pending)
        if (x.d.uuid == d.uuid) return;
    if (g_pending.size() < 32) g_pending.push_back({player, d});
}
// 2026-12-11 22:14-22:20 (2f6a106): most hits ran within 20 ms, some 6-7 s later (the MULE's damage component
// updates less often when it is not close or not in a fight): after 5 s they were taken for this game's own
// knock-outs and sent back. Keep this echo filter only. Never resubmit a queued hit.
constexpr unsigned long long kQueuedMs = 60000;

// Briefly group confirmed outcomes. Never announce a queued hit as a fall.
struct KoFeed {
    unsigned n = 0;
    unsigned long long last_ms = 0;
};
KoFeed g_ko_feed[4];

// The game's own mark on a MULE while a player chokes it: set when it takes the choke's first hit (0x1A452A8), and until it is off the
// MULE takes no other hit than the one that ends it (0x1A4D8B3).
constexpr std::uint16_t kChokeEnd = 0x23F;  // PlayerRopeStrangle
bool Choked(void* dmg) { return Rd<std::uint32_t>(Rd<void*>(Rd<void*>(dmg, 0xA00), 0x1F0), 0x2DC) >> 9 & 1; }

bool CanPrepareHit() { return g_have_tmpl || game::Get().damage_info_init; }

// The damage component's "receive a hit" (vtable +0x80; DSBanditDamageComponent 0x18A4FD0): copies the record, sets
// +0xFA, and appends it to the component's hit queue (+0x60, 0x100 bytes an entry, append 0x18A7730). The queue
// runs on the component's next update (0x18A0930): the hit's gauges and state (+0xABC/+0xABD), the reaction, the
// defeat check (+0x2F8: the state changed) and the defeat (+0x308, npc_defeat), the same as for a hit of your own.
// Construct in place. The two inline arrays contain pointers into this very buffer.
// Never accept a network-supplied damage record or persist a constructed fallback.
bool DefaultHit(void* info) {
    const auto ctor = reinterpret_cast<void*(__fastcall*)(void*)>(game::Get().damage_info_init);
    if (!ctor) return false;
    __try {
        return ctor(info) == info;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool QueueHit(void* dmg, void* info) {
    __try {
        void** vt = *reinterpret_cast<void***>(dmg);
        const auto fn = reinterpret_cast<void(__fastcall*)(void*, void*)>(vt[0x80 / 8]);
        static const auto image = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
        const auto a = reinterpret_cast<std::uintptr_t>(fn);
        if (a < image || a >= image + 0x8000000) return false;  // not the game's code: not a damage component
        fn(dmg, info);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool WriteGauge(void* dmg, int i, float value) {
    __try {
        char* b = *reinterpret_cast<char**>(static_cast<char*>(dmg) + kDmgGauges);
        if (!b || !(*reinterpret_cast<std::uint8_t*>(b + 0x28 + 0x28 * i) & 1)) return false;
        std::memcpy(b + 0x34 + 0x28 * i, &value, sizeof(value));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Applies a partner's knock-out to this world's matched, standing MULE: its gauge for the defeat type to 0, then a
// copy of a real damage record (no attacker) given to the MULE as a hit, so the game runs the whole hit and the MULE
// falls with its own faint / sleep / restrain reaction. 2026-12-11 21:15 (0f42f3c): calling npc_defeat directly set
// "Faint" but the MULE kept standing (the state bytes and the fall come from the hit pass around it), and one hit
// downed it. A kill is applied as a faint (spec: carried-over kills only as faints).
// Returns the text for the log.
std::string ApplyOutcome(int player, const net::EnemyDefeat& d, void* ent, void* dmg, int state_here, bool cutscene) {
    if (!g_outcomes) return "log only (enemy_sync=0, or off after a fault)";
    if (state_here != 4) return "not applied: already down here";
    if (cutscene) return "not applied: a cutscene is playing";
    if (!dmg) return "not applied: no damage component (too far: the game simplifies MULEs beyond ~300 m)";
    if (!CanPrepareHit()) return "not applied yet: no local template or constructor";
    const std::string key = HexBytes(d.uuid.data(), 16);
    if (g_applied.count(key)) return "not applied: done once already";
    const int type = d.type == 0 ? 1 : d.type;  // Dead -> Faint
    if (type < 1 || type > 3) return "not applied: unknown defeat type";
    if (!PendingAlive(d.since_ms, GetTickCount64())) return "expired before submission";
    alignas(32) std::uint8_t info[kInfoCopy]{};
    // Asleep or tied up: an empty hit. The kept record is of a knock-out, and its damage empties the faint gauge too; the game takes the first
    // empty one (life, faint, sleep, restrain: 0x1A458B0), so the MULE would lie unconscious here (docs/re/special-weapons.md).
    bool empty = false;
    if constexpr (kDevTools) empty = type != 1 && DefaultHit(info);
    if (empty) LOG("[enemy] sync: event %u is given as an empty hit", d.event);
    else if (g_have_tmpl) std::memcpy(info, g_tmpl, kInfoCopy);
    else {
        if (!DefaultHit(info)) return "not applied: local damage record initialization failed";
        LOG("[enemy] sync: initialized local record for event %u before first local knockout", d.event);
    }
    // 2026-12-11 21:04:25 (guest, c85e1e6): the second knock-out applied crashed in the game's defeat (DS2.exe
    // +0x206404D writing 0xFF000690, from npc_defeat +0x3A) and the game froze; the first (21:01:11) had worked. The
    // template was then a knock-out by a shot from 49 m: the copied record still pointed at objects of that hit (the
    // bullet, the weapon) long gone. Every heap address in the copy is cleared (8-byte fields holding a value in the
    // user heap range, not inside DS2.exe), as the attacker already is: the game null-checks these.
    const int cleared = g_have_tmpl && !empty ? ClearHeapAddresses(std::span<std::uint8_t>(info, kInfoCopy), ImageBase(), 0x8000000) : 0;
    static int s_clear_logs = 0;
    if (s_clear_logs++ < 5) LOG("[enemy] outcomes: %d heap address(es) cleared in the copied damage record", cleared);
    info[kInfoDefeated] = 1;
    // From nobody. 0 is this game's player (the top byte is what the game looks at: 0x18AFBE7): until 2026-12-28 a partner's
    // knock-out counted as yours, and could cost you 10 likes. +0xFB: no entry in your own record of deeds.
    const std::uint64_t nobody = ~0ull;
    std::memcpy(info + kInfoAttacker, &nobody, sizeof(nobody));
    info[0xFB] = 1;
    if constexpr (kDevTools)
        if (Choked(dmg)) std::memcpy(info + kInfoAttack, &kChokeEnd, sizeof(kChokeEnd));
    if (!WriteGauge(dmg, type, 0.0f)) return "not applied: that gauge is missing on this MULE";
    if (!QueueHit(dmg, info)) {
        g_outcomes = false;
        feed::Post("Wilder Together: shared MULE knock-outs off (a fault, see the log)");
        return "FAULT giving the MULE the hit: knock-out sharing turned off for this game run";
    }
    if (g_queued.size() < 256) g_queued[dmg] = {GetTickCount64(), player, d};
    if (g_applied.size() < 512) g_applied.insert(key);

    Gauges g{};
    const bool ok = ReadGauges(dmg, &g);
    char b[200];
    std::snprintf(b, sizeof(b), "QUEUED as %s (gauge %d set to 0, the hit given to the MULE: it falls when the game "
                  "runs it); gauges [%s]", kDefeats[type], type, ok ? GaugeText(g).c_str() : "?");
    (void)ent;
    return b;
}

// ---- The enemy report (net/enemies.hpp; log only) ----
std::deque<net::EnemyDefeat> g_my_defeats;  // newest first, at most kEnemyDefeatsMax
std::vector<net::EnemyCamp> g_walk_camps;   // the camps within 1 km found by the current walk
std::vector<net::EnemyCamp> g_my_camps;     // the last whole walk's, nearest first
net::EnemyCamp g_my_area{.kind = 0};        // the BT boss area that is on here; kind 0: none
bool g_report_dirty = false;
std::uint32_t g_event = 0;  // random start per game run (a restarted game never repeats a receiver's remembered ids)

net::EnemyFamily FamilyOf(const std::string& entity_cls, const char* damage_cls) {
    const std::string all = entity_cls + " " + (damage_cls ? damage_cls : "");
    if (all.find("Bandit") != std::string::npos) return net::EnemyFamily::mule;
    if (damage_cls && IsMechDamage(damage_cls)) return net::EnemyFamily::mech;
    return net::EnemyFamily::other;
}
const char* FamilyName(net::EnemyFamily f) {
    return f == net::EnemyFamily::mule ? "MULE" : f == net::EnemyFamily::mech ? "ghost mech" : "enemy";
}

void ReportDefeat(const Who& w, bool alive, const char* damage_cls, int type, ULONGLONG since) {
    if (!g_event) g_event = static_cast<std::uint32_t>(GetTickCount64() * 2654435761ull) ^ GetCurrentProcessId() ^ 0x5EED;
    net::EnemyDefeat d;
    d.since_ms = since;
    d.event = g_event++;
    d.family = alive ? FamilyOf(w.cls, damage_cls) : net::EnemyFamily::other;
    d.type = static_cast<std::uint8_t>(type >= 0 && type <= net::kLetGo ? type : 4);
    if (w.has_uuid) d.flags |= net::EnemyDefeat::kHasUuid, d.uuid = w.uuid_raw;
    if (w.has_cid) d.flags |= net::EnemyDefeat::kHasCid, d.cid = w.cid_raw;
    if (w.have_pos) {
        d.flags |= net::EnemyDefeat::kHasPos;
        for (int k = 0; k < 3; ++k) d.pos[k] = static_cast<float>(w.pos[k]);
    }
    g_my_defeats.push_front(d);
    while (g_my_defeats.size() > net::kEnemyDefeatsMax) g_my_defeats.pop_back();
    g_report_dirty = true;
}

void PublishReport() {
    if (!session::Active()) return;
    net::Enemies e;
    e.defeats.assign(g_my_defeats.begin(), g_my_defeats.end());
    e.camps = g_my_camps;
    if (g_my_area.kind) e.camps.insert(e.camps.begin(), g_my_area);
    session::PublishLocalEnemies(e);
    g_report_dirty = false;
}

// The BTs that died here a moment ago, by entity id: SenseBTs checks that each is off the radar.
std::map<std::uint64_t, unsigned long long> g_bt_fell;

void DrainDefeats(const double* me, bool have_me) {
    Defeat local[64];
    unsigned n, lost;
    AcquireSRWLockExclusive(&g_ring_lock);
    n = g_ring_n, lost = g_ring_lost;
    std::memcpy(local, g_ring, sizeof(Defeat) * n);
    g_ring_n = 0, g_ring_lost = 0;
    ReleaseSRWLockExclusive(&g_ring_lock);
    if (lost) LOG("[enemy] %u defeat(s) not logged (more than 64 in one frame)", lost);
    for (unsigned i = 0; i < n; ++i) {
        const Defeat& d = local[i];
        // Still the same entity (it may have been removed since the hook)?
        const bool alive = d.entity && Rd<std::uint64_t>(d.entity, kEntityId) == d.entity_id;
        const Who w = alive ? Identify(d.entity) : Who{};
        char where[96] = "position unknown";
        if (w.have_pos)
            std::snprintf(where, sizeof(where), "at %.1f %.1f %.1f (%.0f m from you)", w.pos[0], w.pos[1], w.pos[2],
                          have_me ? Dist(w.pos, me) : -1.0);
        LOG("[enemy] defeat: %s (by gauges) class %s, damage %s, low %s, uuid %s, cid %s, entity id %016llX, %s; "
            "attacker %016llX attack %08X; gauges before [%s] after [%s]; thread %lu (frame thread %lu)%s",
            d.ok_after ? kDefeats[DefeatType(d.after)] : "?", alive ? w.cls.c_str() : "?", game::ClassName(d.comp),
            alive ? w.low_cls.c_str() : "?", w.uuid.c_str(), w.cid.c_str(), d.entity_id, where, d.attacker, d.attack,
            d.ok_before ? GaugeText(d.before).c_str() : "?", d.ok_after ? GaugeText(d.after).c_str() : "?", d.thread,
            GetCurrentThreadId(), alive ? "" : " (entity gone before the log)");
        if (const auto kind = d.entity_id >> 56; (kind == 5 || kind == 6) && d.ok_after && DefeatType(d.after) == 0)
            g_bt_fell[d.entity_id] = GetTickCount64();
        const auto q = g_queued.find(d.comp);
        if (q != g_queued.end()) {  // the partner's knock-out, run by the game: not this game's own
            const auto& queued = q->second;
            const bool confirmed = d.ok_after && DefeatType(d.after) != 4;
            const bool timely = PendingAlive(queued.d.since_ms, d.since_ms);
            LOG("[enemy] sync: %s event %u at %llu ms, engine delay %llu ms, no echo",
                !confirmed ? "unconfirmed" : timely ? "confirmed" : "late engine confirmation",
                queued.d.event, d.since_ms - queued.d.since_ms, d.since_ms - queued.ms);
            if (confirmed) {
                ++g_applied_n;
                if (timely && queued.player >= 0) {  // -1: downed again after a faint (SyncMules)
                    KoFeed& kf = g_ko_feed[queued.player & 3];
                    if (!kf.n++) kf.last_ms = GetTickCount64();
                }
            }
            if (confirmed && queued.d.family == net::EnemyFamily::mech)
                LOG("[mech] mech %s, destroyed by another player, is destroyed here too", w.uuid.c_str());
            if (confirmed && queued.d.family == net::EnemyFamily::other)
                LOG("[bt] BT %s, killed by another player, is gone here too", w.uuid.c_str());
            g_queued.erase(q);
            continue;
        }
        // Down before you were there: the load of a world did it, nobody else gets it. Each one the host was told cost it 10 likes
        // ("mistreatment of porters", 2026-12-28 22:27 and 22:50).
        if (have_me) {
            ReportDefeat(w, alive, game::ClassName(d.comp), d.ok_after ? DefeatType(d.after) : 4, d.since_ms);
            if (w.has_uuid && d.ok_after && FamilyOf(w.cls, game::ClassName(d.comp)) == net::EnemyFamily::mule)
                specials::NoteDown(w.uuid_raw, DefeatType(d.after), static_cast<std::uint16_t>(d.attack), d.attacker);
        }
        else LOG("[enemy] that one came with a load: not told to the others");
        KeepTemplate(d, alive ? w.cls : std::string(), game::ClassName(d.comp));
    }
    const unsigned long long now = GetTickCount64();
    for (auto it = g_queued.begin(); it != g_queued.end();) {
        if (!it->second.expired && !PendingAlive(it->second.d.since_ms, now)) {
            it->second.expired = true;
            LOG("[enemy] sync: event %u missed 5 s deadline waiting for engine confirmation, no retry",
                it->second.d.event);
        }
        if (now - it->second.ms < kQueuedMs) { ++it; continue; }
        g_applied.erase(HexBytes(it->second.d.uuid.data(), 16));
        it = g_queued.erase(it);
    }
}

struct Camp {
    int phase = -1;
    int members = -1;
    bool loaded = false, have_pos = false;
    double pos[3] = {};
};
std::unordered_map<std::string, Camp> g_camps;  // by manager + uuid
unsigned long long g_camps_ms = 0, g_camp_summary_ms = 0, g_census_ms = 0, g_tod_ms = 0;

void WalkCamps(const char* which, void* global, const double* me, bool have_me, bool summary) {
    void* mgr = Rd<void*>(global, 0);
    if (!mgr) return;
    const int n = Rd<int>(mgr, kCpCount);
    const char* arr = Rd<const char*>(mgr, kCpArray);
    int used = 0, live = 0, close_by = 0;
    for (int i = 0; arr && i < n && i < 1024; ++i) {
        const char* e = Rd<const char*>(arr, std::size_t(i) * 8);
        if (!e || Rd<std::int64_t>(e, kCpId) == -1) continue;
        ++used;
        const std::string uuid = Hex(e + kCpUuid, 16);
        void* comp = Rd<void*>(e, kCpComp);
        const int saved = Rd<std::uint8_t>(e, kCpSavedPhase);
        const int phase = comp ? Rd<std::uint8_t>(comp, kCompPhase) : saved;
        const int members = comp ? Rd<int>(comp, kCompMembers) : -1;
        if (comp) ++live;
        double pos[3] = {};
        bool have_pos = false;
        if (void* ent = Rd<void*>(e, kCpEntity)) {
            game::WorldTransform t{};
            if (game::GetWorldTransform(ent, &t)) {
                have_pos = true;
                for (int k = 0; k < 3; ++k) pos[k] = t.pos[k];
            }
        }
        const double d = have_pos && have_me ? Dist(pos, me) : -1;
        if (d >= 0 && d < 1000) ++close_by;
        Camp& c = g_camps[std::string(which) + uuid];
        const bool first = c.phase == -1;
        c.loaded = comp != nullptr, c.have_pos = have_pos;
        for (int k = 0; k < 3; ++k) c.pos[k] = pos[k];
        if (d >= 0 && d <= net::kEnemyCampRangeM && g_walk_camps.size() < 64) {  // for the report
            net::EnemyCamp rc;
            game::ReadMemory(e + kCpUuid, rc.uuid.data(), rc.uuid.size());
            rc.kind = std::strcmp(which, "mech") == 0 ? 2 : 1;
            rc.phase = static_cast<std::uint8_t>(phase >= 0 && phase <= 4 ? phase : 0);
            rc.members = static_cast<std::uint8_t>(comp && members >= 0 ? std::min(members, 254) : 255);
            rc.loaded = comp != nullptr;
            rc.dist_dm = static_cast<std::uint32_t>(d * 10.0);
            g_walk_camps.push_back(rc);
        }
        if (first || c.phase != phase || c.members != members) {
            const char* name = phase >= 0 && phase <= 4 ? kPhases[phase] : "?";
            if (first)
                LOG("[enemy] camp %s %s: %s (saved %d)%s, members %d, extinction bytes %s, at %.1f %.1f %.1f (%.0f m)",
                    which, uuid.c_str(), name, saved, comp ? "" : " (not loaded)", members,
                    comp ? Hex(static_cast<char*>(comp) + kCompExtinct, 8).c_str() : "-", pos[0], pos[1], pos[2], d);
            else
                LOG("[enemy] camp %s %s: %s -> %s, members %d -> %d (%.0f m from you)", which, uuid.c_str(),
                    c.phase >= 0 && c.phase <= 4 ? kPhases[c.phase] : "?", name, c.members, members, d);
            c.phase = phase, c.members = members;
        }
    }
    if (summary) LOG("[enemy] %s camps: %d in the list (%d loaded, %d within 1 km)", which, used, live, close_by);
}

// ---- Who the MULEs chase (issue #41, log only) ----
// Every player's position here: you, and each other player's copy (body slots 1..3).
struct PlayerAt {
    const char* who;
    double pos[3];
};
int Players(const double* me, PlayerAt* out) {
    static const char* const kNames[4] = {"you", "copy 1", "copy 2", "copy 3"};
    int n = 0;
    out[n++] = {kNames[0], {me[0], me[1], me[2]}};
    for (int slot = 1; slot <= 3; ++slot) {
        game::WorldTransform t{};
        if (void* b = game::BodyInSlot(slot); b && game::GetWorldTransform(b, &t))
            out[n++] = {kNames[slot], {t.pos[0], t.pos[1], t.pos[2]}};
    }
    return n;
}
std::string Nearest(const double* at, const PlayerAt* ps, int n) {
    std::string s;
    int best = -1;
    double bd = 1e18;
    char b[48];
    for (int i = 0; i < n; ++i) {
        const double d = Dist(at, ps[i].pos);
        std::snprintf(b, sizeof(b), "%s%s %.0f m", i ? ", " : "", ps[i].who, d);
        s += b;
        if (d < bd) bd = d, best = i;
    }
    return std::string("nearest ") + (best >= 0 ? ps[best].who : "-") + " (" + s + ")";
}
unsigned long long g_chase_ms = 0;
int g_chase_lines = 0;
constexpr int kMaxChaseLines = 600;
constexpr std::size_t kCampTarget = 0x100 + 0x1A8;  // the camp's alert target, double3 (block+0x1A8)
std::unordered_map<std::string, double> g_mule_last_d[4];  // uuid -> distance to each player at the last line

// While a camp near you is on Alert: every 5 s, its target and each standing MULE within kNear with the distance to
// every player and the change since the last line (who it closes in on).
// Issue #41: the AI-facing components (stimuli, faction, target selection) of your body and of each copy, once per
// body. The copies' per-frame updates are muted (mute.cpp): a stimulus that must update to be seen would explain why
// MULEs never chase a partner.
std::string AiParts(void* e) {
    std::string out;
    const std::string sig = game::PartSignature(e);
    std::size_t at = sig.find('|');
    while (at != std::string::npos) {
        const std::size_t next = sig.find('|', at + 1);
        const std::string c = sig.substr(at + 1, next == std::string::npos ? std::string::npos : next - at - 1);
        if (c.find("Stimul") != std::string::npos || c.find("Faction") != std::string::npos ||
            c.find("AI") != std::string::npos || c.find("Sensor") != std::string::npos ||
            c.find("Target") != std::string::npos || c.find("Perception") != std::string::npos)
            out += (out.empty() ? "" : " ") + c;
        at = next;
    }
    return out.empty() ? "none" : out;
}

void LogAiParts() {
    static void* seen[4] = {};
    void* bodies[4] = {game::LocalPlayerEntity(), game::BodyInSlot(1), game::BodyInSlot(2), game::BodyInSlot(3)};
    static const char* const kNames[4] = {"you", "copy 1", "copy 2", "copy 3"};
    for (int i = 0; i < 4; ++i) {
        if (!bodies[i] || bodies[i] == seen[i]) continue;
        seen[i] = bodies[i];
        LOG("[chase] AI parts of %s (%p): %s", kNames[i], bodies[i], AiParts(bodies[i]).c_str());
    }
}

void LogChase(const double* me, unsigned long long now) {
    if (g_chase_lines >= kMaxChaseLines || now - g_chase_ms < 5000) return;
    bool alert = false;
    for (const auto& [k, c] : g_camps)
        if (c.phase == 4 && c.have_pos && Dist(c.pos, me) < kNear) alert = true;
    if (!alert) return;
    g_chase_ms = now;
    PlayerAt ps[4];
    const int np = Players(me, ps);
    // camp targets
    for (void* global : {game::Get().bandit_manager, game::Get().ghostmech_manager}) {
        void* mgr = Rd<void*>(global, 0);
        const int n = mgr ? Rd<int>(mgr, kCpCount) : 0;
        const char* arr = mgr ? Rd<const char*>(mgr, kCpArray) : nullptr;
        for (int i = 0; arr && i < n && i < 1024 && g_chase_lines < kMaxChaseLines; ++i) {
            const char* e = Rd<const char*>(arr, std::size_t(i) * 8);
            void* comp = e && Rd<std::int64_t>(e, kCpId) != -1 ? Rd<void*>(e, kCpComp) : nullptr;
            if (!comp || Rd<std::uint8_t>(comp, kCompPhase) != 4) continue;
            const double t[3] = {Rd<double>(e, kCampTarget), Rd<double>(e, kCampTarget + 8), Rd<double>(e, kCampTarget + 16)};
            ++g_chase_lines;
            LOG("[chase] camp %s on Alert: its target %.1f %.1f %.1f, %s", Hex(e + kCpUuid, 16).c_str(), t[0], t[1], t[2],
                Nearest(t, ps, np).c_str());
        }
    }
    void* mgr = Rd<void*>(game::Get().bandit_manager, 0);
    const int n = mgr ? Rd<int>(mgr, kMuleCount) : 0;
    const char* arr = mgr ? Rd<const char*>(mgr, kMuleArray) : nullptr;
    for (int i = 0; arr && i < n && i < 2048 && g_chase_lines < kMaxChaseLines; ++i) {
        const char* r = arr + std::size_t(i) * kMuleSize;
        void* ent = Rd<std::int64_t>(r, 8) != -1 ? Rd<void*>(r, kMuleEntity) : nullptr;
        if (!ent) continue;
        const Who w = Identify(ent);
        if (!w.have_pos || Dist(w.pos, me) > kNear) continue;
        Gauges g{};
        void* dmg = ComponentLike(ent, "DamageComponent");
        if (dmg && ReadGauges(dmg, &g) && DefeatType(g) != 4) continue;  // knocked out or dead
        std::string moves;
        for (int k = 0; k < np; ++k) {
            const double d = Dist(w.pos, ps[k].pos);
            auto [it, fresh] = g_mule_last_d[k].try_emplace(w.uuid, d);
            char b[48];
            if (!fresh) std::snprintf(b, sizeof(b), "%s%s %+.0f m", moves.empty() ? "" : ", ", ps[k].who, d - it->second), moves += b;
            it->second = d;
        }
        ++g_chase_lines;
        LOG("[chase] MULE %s at %.1f %.1f %.1f: %s; in 5 s: %s", w.uuid.c_str(), w.pos[0], w.pos[1], w.pos[2],
            Nearest(w.pos, ps, np).c_str(), moves.empty() ? "first line" : moves.c_str());
    }
}

std::unordered_set<std::string> g_seen_mules;  // per game run: uuid/cid + defeat type, logged once each

void Census(const double* me) {
    void* mgr = Rd<void*>(game::Get().bandit_manager, 0);
    if (!mgr) return;
    const int n = Rd<int>(mgr, kMuleCount);
    const char* arr = Rd<const char*>(mgr, kMuleArray);
    int used = 0, loaded = 0, close_by = 0;
    for (int i = 0; arr && i < n && i < 2048; ++i) {
        const char* r = arr + std::size_t(i) * kMuleSize;
        if (Rd<std::int64_t>(r, 8) == -1) continue;
        ++used;
        void* ent = Rd<void*>(r, kMuleEntity);
        if (!ent) continue;
        ++loaded;
        const Who w = Identify(ent);
        if (!w.have_pos) continue;
        const double d = Dist(w.pos, me);
        if (d > kNear) continue;
        ++close_by;
        Gauges g{};
        void* dmg = ComponentLike(ent, "DamageComponent");
        const bool gauges = dmg && ReadGauges(dmg, &g);
        const int state = gauges ? DefeatType(g) : 4;
        const std::string key = w.uuid + w.cid + char('0' + state);
        if (g_seen_mules.size() < 4000 && g_seen_mules.insert(key).second)
            LOG("[enemy] MULE %s: uuid %s, cid %s, class %s, low %s, at %.1f %.1f %.1f (%.0f m), %s, gauges [%s]",
                state == 4 ? "standing" : kDefeats[state], w.uuid.c_str(), w.cid.c_str(), w.cls.c_str(),
                w.low_cls.c_str(), w.pos[0], w.pos[1], w.pos[2], d, dmg ? game::ClassName(dmg) : "no damage component",
                gauges ? GaugeText(g).c_str() : "?");
    }
    static int s_last = -1;
    if (close_by != s_last) {
        s_last = close_by;
        LOG("[enemy] MULE records: %d in use, %d loaded, %d within %.0f m", used, loaded, close_by, kNear);
    }
}

// ---- Partners' reports (log only) ----
net::EnemyDedup g_dedup;
// Each partner's camps as last logged: uuid hex -> phase, per player.
std::unordered_map<std::string, int> g_partner_camps[4];
struct SyncCounts {
    unsigned match = 0, too_far = 0, cid_only = 0, none = 0, not_looked = 0;
};
SyncCounts g_counts;
unsigned long long g_counts_ms = 0;

std::string PlayerText(int p) {
    char b[32];
    if (p == 0) std::snprintf(b, sizeof(b), "the host (player 1)");
    else std::snprintf(b, sizeof(b), "guest %d (player %d)", p, p + 1);
    return b;
}
std::string HexBytes(const std::uint8_t* b, std::size_t n) {
    std::string s;
    char x[3];
    for (std::size_t i = 0; i < n; ++i) {
        std::snprintf(x, sizeof(x), "%02x", b[i]);
        s += x;
    }
    return s;
}

// ---- BTs (log only; docs/re/bt-sync.md) ----
// The gazers and catchers loaded now (the entity id's top byte is 6 or 5), read from the game's own two pools every
// 200 ms. Noting them as they were built never caught one (runs to 2026-12-26). An entry whose entity no longer holds
// that same component is dropped (gone, or the memory reused).
struct Bt {
    void* entity;
    void* dmg;  // null: none found
};
std::vector<Bt> g_bts;  // game thread only
constexpr std::size_t kBtsMax = 512;
constexpr double kBtCensusM = 150.0, kBtMatchM = 30.0;

bool BtAlive(const Bt& b) {
    return game::IsKindOf(b.entity, ".?AVEntity@@") && ComponentLike(b.entity, "BTDamageComponent") == b.dmg;
}

std::string BtText(const Bt& b, const double* from) {
    Gauges g{};
    const bool gauges = ReadGauges(b.dmg, &g);
    game::WorldTransform t{};
    char s[260];
    const std::uint64_t id = Rd<std::uint64_t>(b.entity, kEntityId);
    std::array<std::uint8_t, 16> guid{};
    const std::string name = SpawnGuid(b.entity, &guid) ? HexBytes(guid.data(), 16) : "-";
    if (!game::GetWorldTransform(b.entity, &t)) {
        std::snprintf(s, sizeof(s), "id %016llX name %s (place unknown), life %s", id, name.c_str(),
                      gauges ? GaugeText(g).c_str() : "?");
        return s;
    }
    char far_[24] = "";
    if (from) std::snprintf(far_, sizeof(far_), " (%.1f m)", Dist(t.pos, from));
    std::snprintf(s, sizeof(s), "id %016llX name %s at %.1f %.1f %.1f%s, %s", id, name.c_str(), t.pos[0], t.pos[1], t.pos[2], far_,
                  gauges ? GaugeText(g).c_str() : "?");
    return s;
}

// One pool's live records (each: +8 the BT's entity id) into g_bts.
void AddBts(void* global, std::size_t count, std::size_t list) {
    const void* mgr = Rd<const void*>(global, 0);
    const int n = Rd<int>(mgr, count);
    const char* records = Rd<const char*>(mgr, list);
    for (int i = 0; records && i < n && g_bts.size() < kBtsMax; ++i) {
        const auto id = Rd<std::uint64_t>(Rd<const void*>(records, std::size_t(i) * 8), 8);
        if (!id || id == ~0ull) continue;
        if (void* e = game::EntityFromId(id)) g_bts.push_back({e, ComponentLike(e, "BTDamageComponent")});
    }
}

void RefreshBts(unsigned long long now) {
    static unsigned long long s_ms = 0;
    if (now - s_ms < 200) return;
    s_ms = now;
    g_bts.clear();
    AddBts(game::Get().gazer_manager, 0x20, 0x28);
    AddBts(game::Get().catcher_manager, 0x88, 0x90);
    static std::size_t s_most = 0;
    if (g_bts.size() > s_most) s_most = g_bts.size(), LOG("[bt] the game has %zu BT(s) loaded, the most so far", s_most);
}

// Every 2 s: drops the gone ones; while BTs are within kBtCensusM of you, lists them (on the first sight and every
// 30 s), so the logs of two worlds in the same BT area show whether a BT has the same id and place in both.
void BtCensus(const double* me, unsigned long long now) {
    std::erase_if(g_bts, [](const Bt& b) { return !BtAlive(b); });
    static unsigned long long s_listed_ms = 0;
    static bool s_near = false;
    std::vector<const Bt*> seen;
    for (const Bt& b : g_bts) {
        game::WorldTransform t{};
        if (game::GetWorldTransform(b.entity, &t) && Dist(t.pos, me) <= kBtCensusM) seen.push_back(&b);
    }
    if (seen.empty()) {
        if (s_near) LOG("[bt] no BT within %.0f m any more (%zu noted in this world)", kBtCensusM, g_bts.size());
        s_near = false;
        return;
    }
    if (s_near && now - s_listed_ms < 30000) return;
    s_near = true, s_listed_ms = now;
    std::string list;
    for (std::size_t i = 0; i < seen.size() && i < 16; ++i) list += (i ? "; " : "") + BtText(*seen[i], me);
    LOG("[bt] %zu BT(s) within %.0f m of you at %.0f %.0f %.0f: %s%s", seen.size(), kBtCensusM, me[0], me[1], me[2],
        list.c_str(), seen.size() > 16 ? "; ..." : "");
}

// ---- Ghost mechs (docs/re/mech-sync.md) ----
// The mech manager's four lists: a count, then at +8 the records, laid out as the MULEs' (+8 its id, +0x88 its entity).
struct MechList {
    std::size_t at, size;
};
constexpr MechList kMechLists[] = {{0x180, 0x160}, {0x190, 0x160}, {0x1A0, 0x160}, {0x1B0, 0x170}};

struct Mech {
    void* entity;
    void* dmg;
};

std::vector<Mech> LoadedMechs() {
    std::vector<Mech> out;
    void* mgr = Rd<void*>(game::Get().ghostmech_manager, 0);
    for (const MechList& l : kMechLists) {
        const int n = mgr ? Rd<int>(mgr, l.at) : 0;
        const char* arr = mgr ? Rd<const char*>(mgr, l.at + 8) : nullptr;
        for (int i = 0; arr && i < n && i < 512; ++i) {
            const char* r = arr + std::size_t(i) * l.size;
            void* ent = Rd<std::int64_t>(r, 8) != -1 ? Rd<void*>(r, kMuleEntity) : nullptr;
            void* dmg = ent ? ComponentLike(ent, "DamageComponent") : nullptr;
            if (dmg && IsMechDamage(game::ClassName(dmg))) out.push_back({ent, dmg});
        }
    }
    return out;
}

// Each mech near you once, and again when it is destroyed: its name to compare between two players' logs, and what moves it
// (the walk of a followed mech is to be built on that).
void MechCensus(const double* me) {
    static std::unordered_set<std::string> s_seen;
    const std::vector<Mech> mechs = LoadedMechs();
    static std::size_t s_most = 0;
    if (mechs.size() > s_most) s_most = mechs.size(), LOG("[mech] the game has %zu mech(s) loaded, the most so far", s_most);
    for (const Mech& m : mechs) {
        const Who w = Identify(m.entity);
        Gauges g{};
        if (!w.have_pos || Dist(w.pos, me) > kNear || !ReadGauges(m.dmg, &g)) continue;
        const bool down = (g.flags[0] & 1) && g.cur[0] <= 0;
        if (s_seen.size() >= 4000 || !s_seen.insert(w.uuid + w.cid + (down ? "0" : "1")).second) continue;
        void* mover = ComponentLike(m.entity, "Mover");
        const bool ground = mover && std::strstr(game::ClassName(mover), "DSNpcGroundMover");
        void* controller = ground ? Rd<void*>(mover, 0xC10) : nullptr;
        const std::string mover_cls = mover ? game::ClassName(mover) : "none";
        const std::string controller_cls = controller ? game::ClassName(controller) : "none";
        LOG("[mech] %s mech: uuid %s, cid %s, damage %s, at %.1f %.1f %.1f (%.0f m), gauges [%s], mover %s, controller %s",
            down ? "destroyed" : "standing", w.uuid.c_str(), w.cid.c_str(), game::ClassName(m.dmg), w.pos[0], w.pos[1], w.pos[2],
            Dist(w.pos, me), GaugeText(g).c_str(), mover_cls.c_str(), controller_cls.c_str());
    }
}

// A hit for far more than its whole life, from nobody, given as a MULE's is (QueueHit). The game takes the damage off its life
// (0x1887480), and at 0 it destroys the mech itself (0x19815B0). Its life is not written here: the game wants to see it go from
// above 0 to 0. A mech that cannot be hurt now stays (0x18AF5B0). A BT takes it the same way (docs/re/watchers.md).
bool DestroyByHit(void* dmg, float full) {
    alignas(32) std::uint8_t info[kInfoCopy]{};
    if (!DefaultHit(info)) return false;       // its attacker is nobody already
    const float damage = full * 1000;          // the game may lower it by where and what it was hit with
    std::memcpy(info, &damage, sizeof(damage));
    info[0xFB] = 1;                            // no entry in your own record of deeds
    return QueueHit(dmg, info);
}

std::vector<WaitingMech> g_waiting_mechs;  // game thread only

void DestroyWaitingMechs(unsigned long long now) {
    static unsigned long long s_ms = 0;
    if (g_waiting_mechs.empty() || !g_outcomes || now - s_ms < 500) return;
    s_ms = now;
    const std::vector<Mech> mechs = LoadedMechs();
    std::vector<Who> who;
    for (const Mech& m : mechs) who.push_back(Identify(m.entity));
    std::erase_if(g_waiting_mechs, [&](const WaitingMech& w) {
        if (MechWaitOver(w, now) || !session::PlayerConnected(w.player)) return true;
        const Mech* it = nullptr;
        int same = 0;
        for (std::size_t i = 0; i < mechs.size(); ++i)
            if (who[i].has_uuid && who[i].uuid_raw == w.uuid) it = &mechs[i], ++same;
        if (!same) return false;  // not loaded here yet
        const std::string name = HexBytes(w.uuid.data(), 16);
        if (same > 1) {
            LOG("[mech] mech %s: %d here have that name, left alone", name.c_str(), same);
            return true;
        }
        Gauges g{};
        if (!ReadGauges(it->dmg, &g) || !(g.flags[0] & 1) || g.max[0] <= 0) return false;
        if (g.cur[0] <= 0) return true;  // destroyed here already
        if (g_queued.size() >= 256) return false;
        const bool given = DestroyByHit(it->dmg, g.max[0]);
        if (given) {
            net::EnemyDefeat d;
            d.family = net::EnemyFamily::mech, d.event = w.event, d.type = 0, d.since_ms = now;
            d.flags = net::EnemyDefeat::kHasUuid, d.uuid = w.uuid;
            g_queued[it->dmg] = {now, -1, d};  // its defeat is not told back
        }
        LOG("[mech] mech %s, destroyed by %s: the hit %s here (life was %.0f/%.0f, %.1f s after)", name.c_str(),
            PlayerText(w.player).c_str(), given ? "is given" : "FAILED", g.cur[0], g.max[0], (now - w.since) / 1000.0);
        return true;
    });
}

// ---- A partner's kill of a floating BT, applied here ----
std::vector<BtKill> g_bt_kills;  // game thread only

// Its life to almost nothing, then a deadly hit from nobody in its queue: the game runs the rest, and still keeps alive a BT
// that must not die yet (0x1A789D0). Not through the component's own "receive a hit": that one converts the amounts by the
// attack. From Stranded Together 2 by TrollTaylor (GPL-3.0; npc::Give and Fell in native/mod/features), changed to our
// addresses and reads.
bool KillBt(void* dmg, float full, const double* at) {
    const auto add = reinterpret_cast<void(__fastcall*)(void*, const void*)>(game::Get().damage_queue_add);
    alignas(32) std::uint8_t info[kInfoCopy]{};
    if (!add || !DefaultHit(info)) return false;
    const float life = std::max(1e6f, full * 4);
    std::memcpy(info, &life, sizeof(life));
    std::memcpy(info + 0x20, at, 3 * sizeof(double));  // where it was hit
    const std::uint64_t nobody = ~0ull;                 // 0 would be you: your rewards, your deed
    std::memcpy(info + kInfoAttacker, &nobody, sizeof(nobody));
    info[kInfoDefeated] = 1, info[0xFB] = 1;            // counts; leaves no record of a player's deed
    if (!WriteGauge(dmg, 0, std::max(full * 0.01f, 0.5f))) return false;
    __try {
        add(static_cast<char*>(dmg) + 0x60, info);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_outcomes = false;
        return false;
    }
}

void NoteBtKills(int player, const net::EnemyDefeat& d) {
    if (!g_outcomes || d.type != 0 || !(d.flags & net::EnemyDefeat::kHasUuid)) return;
    for (const net::EnemyDefeat& mine : g_my_defeats)
        if (mine.family == d.family && mine.uuid == d.uuid) return;  // both of you killed it
    NoteBtKill(g_bt_kills, {player, d.event, d.uuid, GetTickCount64()});
}

// Game thread, twice a second, not in a cutscene.
void ApplyBtKills(unsigned long long now) {
    static unsigned long long s_ms = 0;
    if (g_bt_kills.empty() || !g_outcomes || now - s_ms < 500) return;
    s_ms = now;
    std::vector<std::array<std::uint8_t, 16>> names;
    std::vector<Bt> bts;
    for (const Bt& b : g_bts) {
        std::array<std::uint8_t, 16> guid{};
        if (!b.dmg || !BtAlive(b) || Rd<std::uint64_t>(b.entity, kEntityId) >> 56 != 6 || !SpawnGuid(b.entity, &guid)) continue;
        names.push_back(guid), bts.push_back(b);
    }
    std::erase_if(g_bt_kills, [&](const BtKill& k) {
        const std::string name = HexBytes(k.guid.data(), 16);
        if (!k.Alive(now) || !session::PlayerConnected(k.player)) {
            LOG("[bt] BT %s, killed by %s: given up, %s", name.c_str(), PlayerText(k.player).c_str(),
                k.Alive(now) ? "that player left" : "it was not loaded here in 15 minutes");
            return true;
        }
        const int i = OnlyOne(k.guid, names);
        if (i == -1) return false;  // not loaded here (yet)
        if (i == -2) {
            LOG("[bt] BT %s, killed by %s: more than one here has that name, left alone", name.c_str(), PlayerText(k.player).c_str());
            return true;
        }
        const Bt& b = bts[static_cast<std::size_t>(i)];
        Gauges g{};
        game::WorldTransform t{};
        if (!ReadGauges(b.dmg, &g) || !(g.flags[0] & 1) || g.max[0] <= 0 || !game::GetWorldTransform(b.entity, &t)) return false;
        if (g.cur[0] <= 0) return true;  // dead here already
        const bool given = KillBt(b.dmg, g.max[0], t.pos);
        if (given && g_queued.size() < 256) {
            net::EnemyDefeat d;
            d.event = k.event, d.type = 0, d.flags = net::EnemyDefeat::kHasUuid, d.uuid = k.guid, d.since_ms = now;
            g_queued[b.dmg] = {now, -1, d};
        }
        LOG("[bt] BT %s, killed by %s: %s here (life was %.0f/%.0f, %.1f s after the kill)", name.c_str(), PlayerText(k.player).c_str(),
            given ? "the deadly hit is given" : "the deadly hit FAILED", g.cur[0], g.max[0], (now - k.ms) / 1000.0);
        return true;
    });
}

// Whether the BT a partner killed is in this world too, by its name, else the one nearest to where it fell.
std::string NearestBt(const net::EnemyDefeat& d) {
    for (const Bt& b : g_bts) {
        std::array<std::uint8_t, 16> guid{};
        if (!(d.flags & net::EnemyDefeat::kHasUuid) || !BtAlive(b) || !SpawnGuid(b.entity, &guid) || guid != d.uuid) continue;
        const double at[3] = {d.pos[0], d.pos[1], d.pos[2]};
        return "the same BT by name, " + BtText(b, d.flags & net::EnemyDefeat::kHasPos ? at : nullptr);
    }
    if (!(d.flags & net::EnemyDefeat::kHasPos)) return "position unknown: not looked up";
    const double at[3] = {d.pos[0], d.pos[1], d.pos[2]};
    const Bt* best = nullptr;
    double best_m = kBtMatchM;
    for (const Bt& b : g_bts) {
        game::WorldTransform t{};
        if (!BtAlive(b) || !game::GetWorldTransform(b.entity, &t)) continue;
        if (const double m = Dist(t.pos, at); m < best_m) best_m = m, best = &b;
    }
    char s[64];
    std::snprintf(s, sizeof(s), "no BT within %.0f m (%zu noted in this world)", kBtMatchM, g_bts.size());
    return best ? "nearest BT " + BtText(*best, at) : std::string(s);
}

// ---- The boss fight (log only; docs/re/boss-sync.md step 1) ----
// While a catcher fight or a boss battle is on: which BT is the boss, all its parts and each NPC damage part's
// gauges (once), its life on every change (sampled every 250 ms) with the weapon you hold, a status line every 5 s,
// the fight's state bits on each change, and how it ended. Reads only.
constexpr std::uint64_t kBossBattle = 1ull << 16, kAfterBeatBoss = 1ull << 17, kAfterBeatBossTimer = 1ull << 56,
                        kInCombatCatcher = 1ull << 57, kInCombatBt = 1ull << 58;
constexpr std::uint64_t kFightBits = kBossBattle | kAfterBeatBoss | kAfterBeatBossTimer | kInCombatCatcher | kInCombatBt;
constexpr double kBossSearchM = 400.0;
struct Boss {
    Bt bt{};
    std::uint64_t id = 0;
    std::array<std::uint8_t, 16> key{};  // its resource key (zero if unread)
    float life = -1.0f, max = 0.0f;
    unsigned long long sample_ms = 0, status_ms = 0;
    bool missing_logged = false;
};
Boss g_boss;
std::uint64_t g_fight_bits = 0;
net::Boss g_host_boss;                  // guest: the host's newest status
unsigned long long g_host_boss_ms = 0;  // when it came; 0: none

// The entity's resource key, as castload reads it: [[entity+0x68]+0]+0x10.
bool ResourceKey(void* e, std::array<std::uint8_t, 16>* key) {
    void* entry = Rd<void*>(Rd<void*>(e, 0x68), 0);
    return entry && game::ReadMemory(static_cast<char*>(entry) + 0x10, key->data(), key->size());
}
std::string KeyText(const std::array<std::uint8_t, 16>& key) {
    if (key == std::array<std::uint8_t, 16>{}) return "?";
    char s[33];
    for (int i = 0; i < 16; ++i) std::snprintf(s + i * 2, 3, "%02X", key[i]);
    return s;
}

std::string BitsText(std::uint64_t b) {
    std::string s;
    const auto add = [&](std::uint64_t bit, const char* name) {
        if (b & bit) s += (s.empty() ? "" : ", ") + std::string(name);
    };
    add(kBossBattle, "BossBattle"), add(kAfterBeatBoss, "AfterBeatBoss"), add(kAfterBeatBossTimer, "AfterBeatBossForTimer");
    add(kInCombatCatcher, "InCombatCatcher"), add(kInCombatBt, "InCombatBT");
    return s.empty() ? "none" : s;
}

// Every part of the boss (no cut), each NPC damage part's class and gauges, and where a life-gauge part is.
void LogBossParts(void* e, void* local_entity) {
    std::string parts, damage;
    const std::uint32_t n = Rd<std::uint32_t>(e, 0xA0);
    const char* comps = Rd<const char*>(e, 0xA8);
    for (std::uint32_t i = 0; comps && i < n && i < 256; ++i) {
        void* c = Rd<void*>(comps, std::size_t{i} * 8);
        if (!c) continue;
        const char* cls = game::ClassName(c);
        parts += (parts.empty() ? "" : " ") + std::string(cls);
        Gauges g{};
        if (game::IsKindOf(c, ".?AVDSNpcDamageComponent@@") && ReadGauges(c, &g)) {
            char b[96];
            damage += (damage.empty() ? "" : "; ") + std::string(cls) + " [" + GaugeText(g) + "] flags";
            std::snprintf(b, sizeof(b), " %02X %02X %02X %02X", g.flags[0], g.flags[1], g.flags[2], g.flags[3]);
            damage += b;
        }
    }
    LOG("[boss] its parts (%u): %s", n, parts.c_str());
    LOG("[boss] its NPC damage parts: %s", damage.empty() ? "none" : damage.c_str());
    void* on_boss = ComponentLike(e, "LifeGauge");
    void* on_you = local_entity ? ComponentLike(local_entity, "LifeGauge") : nullptr;
    LOG("[boss] a life-gauge part: on the boss %s, on you %s", on_boss ? game::ClassName(on_boss) : "none",
        on_you ? game::ClassName(on_you) : "none");
}

// ---- The owner's rules for one boss together: 1.25 times its life, and a retry keeps the damage (boss-sync.md, section 10) ----
using HitPrepareFn = void(__fastcall*)(void* comp, void* info);
HitPrepareFn g_hit_prepare = nullptr;
std::atomic<void*> g_coop_boss{nullptr};  // the damage part of this world's boss while another player is connected
std::atomic<void*> g_shared_boss{nullptr};  // its entity, in the host's game only
std::atomic<void*> g_kept_alive{nullptr};  // the damage part of a boss that follows the host's
std::atomic<double> g_boss_raw{0};        // what its hits would have taken without the rule
std::atomic<unsigned> g_boss_hits{0};
BossMemory g_boss_memory;
struct BossRules {
    double drop = 0;                      // life it lost by hits, as seen here
    int off = 0;                          // looks at which that did not fit the hits
    bool judged = false;
    float want = 0;                       // the share a retry began with
    unsigned long long retry_ms = 0;      // when; 0: none to check
    int writes = 0;
} g_boss_rules;

// The game's last word on a hit's amount before it is taken off (vtable +0x258), once for each hit on a BT; +0x0 is the amount.
void __fastcall HitPrepareDetour(void* comp, void* info) {
    if (comp && comp == g_coop_boss.load(std::memory_order_relaxed)) {
        float amount = 0;
        Gauges g{};
        if (game::ReadMemory(info, &amount, sizeof(amount)) && std::isfinite(amount) && amount > 0 && ReadGauges(comp, &g)) {
            const float less = HitTaken(amount, g.cur[0], comp == g_kept_alive.load(std::memory_order_relaxed));
            if (game::WriteMemory(info, &less, sizeof(less))) {
                g_boss_raw += std::min(amount, std::max(g.cur[0], 0.0f) / kCoopDamage);  // no more than it had left
                ++g_boss_hits;
            }
        }
    }
    g_hit_prepare(comp, info);
}

// One look at this world's boss while others are connected. Returns its life, lowered if this is a retry.
float BossRulesLook(float life, float max, const double* at, unsigned long long now) {
    BossRules& r = g_boss_rules;
    if (!session::PartnerConnected()) {
        g_boss_memory = {}, r = {}, g_boss_raw = 0, g_boss_hits = 0;
        return life;
    }
    if (max <= 0) return life;
    // A followed boss has the host's life, which is the truth.
    const bool host_life = g_host_boss_ms && now - g_host_boss_ms < 1500 && g_host_boss.max > 0;
    // New here, or the same one filled again after a death.
    if (life > 0 && (g_boss.life < 0 || (g_boss_memory.died && !host_life && life > g_boss.life + max * 0.05f))) {
        const float keep = g_boss_memory.Begin(g_boss.key, at, now);
        r = {}, g_boss_raw = 0, g_boss_hits = 0;
        g_boss.life = life;
        if (keep >= 0) {
            r.want = keep, r.retry_ms = now;
            LOG("[boss] rules: a retry: this boss has %.1f %%, the fight was at %.1f %%", life * 100.0 / max, keep * 100.0);
        }
        if (session::MyPlayer() == 0 && !g_hit_prepare) selfcheck::Auto("boss-health", false, "a function was not found: hits count in full");
    }
    if (life < g_boss.life) r.drop += g_boss.life - life;
    if (r.retry_ms) {
        const float most = host_life ? std::max(r.want, g_host_boss.life / g_host_boss.max) : r.want;
        if (now - r.retry_ms >= 5000) {
            const bool kept = life <= (most + 0.02f) * max && r.writes <= 3;
            selfcheck::Auto("boss-retry", kept, "5 s after a retry it has %.1f %%, the fight was at %.1f %%, lowered %d times", life * 100.0 / max,
                            r.want * 100.0, r.writes);
            if (kept) selfcheck::Ask("boss-retry", "You tried again. Does the boss's life bar go on at about %.0f %%?", life * 100.0 / max);
            r.retry_ms = 0;
        } else if (life > 0 && life > most * max + 1) {
            const float to = std::max(most * max, 1.0f);
            if (WriteGauge(g_boss.bt.dmg, 0, to)) life = to;
            ++r.writes;
        }
    }
    g_boss_memory.Seen(g_boss.key, at, std::clamp(life / max, 0.0f, 1.0f), now);
    // Only the host's boss loses life by nothing but hits: the guests' is set to its share.
    const double raw = g_boss_raw;
    if (session::MyPlayer() == 0 && g_hit_prepare && !r.judged && raw >= max * 0.25) {
        const double part = r.drop / raw;
        const bool fits = std::fabs(part - kCoopDamage) < 0.02;
        if (fits || ++r.off >= 20) {  // a hit counted a moment before its life is gone does not fit yet
            r.judged = true;
            selfcheck::Auto("boss-health", fits, "%u hits worth %.0f took %.0f of its %.0f life: %.3f of each", g_boss_hits.load(), raw, r.drop, max, part);
        }
    }
    if (life <= 0 && g_boss.life > 0)
        LOG("[boss] rules: beaten here, %u hits worth %.0f %% of its life since this try began", g_boss_hits.load(), raw * 100.0 / max);
    return life;
}

void LocalBoss(const double* me, void* local_entity, std::uint64_t bits, unsigned long long now) {
    if (bits != g_fight_bits) {
        LOG("[boss] fight state now: %s (was %s)%s", BitsText(bits).c_str(), BitsText(g_fight_bits).c_str(),
            g_boss.bt.entity && g_boss.max > 0
                ? (", boss life " + std::to_string(static_cast<int>(g_boss.life)) + "/" + std::to_string(static_cast<int>(g_boss.max))).c_str()
                : "");
        g_fight_bits = bits;
    }
    if (!(bits & (kBossBattle | kInCombatCatcher))) {
        if (g_boss.bt.entity)
            LOG("[boss] the fight is over here: boss %016llX last seen at life %.0f/%.0f", g_boss.id, g_boss.life, g_boss.max);
        g_boss = {};
        return;
    }
    if (now - g_boss.sample_ms < 250) return;
    g_boss.sample_ms = now;
    if (g_boss.bt.entity && (!BtAlive(g_boss.bt) || Rd<std::uint64_t>(g_boss.bt.entity, kEntityId) != g_boss.id)) {
        LOG("[boss] the boss %016llX is gone (last life %.0f/%.0f)", g_boss.id, g_boss.life, g_boss.max);
        g_boss = {};
    }
    if (!g_boss.bt.entity) {
        const Bt* best = nullptr;
        double best_m = kBossSearchM;
        for (const Bt& b : g_bts) {
            game::WorldTransform t{};
            if (!BtAlive(b) || !ComponentLike(b.entity, "Catcher") || !game::GetWorldTransform(b.entity, &t)) continue;
            if (const double m = Dist(t.pos, me); m < best_m) best_m = m, best = &b;
        }
        if (!best) {
            if (!g_boss.missing_logged)
                LOG("[boss] no catcher within %.0f m of you (%zu BTs noted in this world)", kBossSearchM, g_bts.size());
            g_boss.missing_logged = true;
            return;
        }
        g_boss.bt = *best;
        g_boss.id = Rd<std::uint64_t>(best->entity, kEntityId);
        if (!ResourceKey(best->entity, &g_boss.key)) g_boss.key = {};
        LOG("[boss] the boss: %s %p, resource %s, %s", game::ClassName(best->entity), best->entity,
            KeyText(g_boss.key).c_str(), BtText(*best, me).c_str());
        LogBossParts(best->entity, local_entity);
    }
    Gauges g{};
    if (!ReadGauges(g_boss.bt.dmg, &g) || !(g.flags[0] & 1)) return;
    float life = g.cur[0];
    const float max = g.max[0];
    game::WorldTransform t{};
    const bool have = game::GetWorldTransform(g_boss.bt.entity, &t);
    if constexpr (kDevTools)
        if (have) life = BossRulesLook(life, max, t.pos, now);
    if (g_boss.life >= 0 && life != g_boss.life)
        LOG("[boss] life %.0f -> %.0f (%+.0f), %.1f %% left; you hold weapon %u, %.0f m from it", g_boss.life, life,
            life - g_boss.life, max > 0 ? life * 100.0 / max : 0.0, local_entity ? game::HeldWeaponId(local_entity) : 0,
            have ? Dist(t.pos, me) : -1.0);
    g_boss.life = life, g_boss.max = max;
    if (now - g_boss.status_ms >= 5000) {
        g_boss.status_ms = now;
        LOG("[boss] status: %016llX life %.0f/%.0f (%.1f %%), at %.1f %.1f %.1f, %.0f m from you; state %s", g_boss.id,
            life, max, max > 0 ? life * 100.0 / max : 0.0, t.pos[0], t.pos[1], t.pos[2], have ? Dist(t.pos, me) : -1.0,
            BitsText(bits).c_str());
    }
}

// ---- The host's boss fight over the network (type 34; boss-sync.md, sections 8 and 9) ----
unsigned g_move = 0, g_move_no = 0;     // the move this world's boss does, and how many it began
unsigned long long g_move_ms = 0;       // when that one began
std::uint64_t BitsOfFlags(std::uint8_t f) {
    return (f & net::Boss::kBossBattle ? kBossBattle : 0) | (f & net::Boss::kInCombatCatcher ? kInCombatCatcher : 0) |
           (f & net::Boss::kAfterBeatBoss ? kAfterBeatBoss : 0);
}

// This world's boss, once it is known: its life, place and move.
int g_boss_target = -1;  // the player the boss goes for, in every game; -1: each game's for its own

void AddBoss(net::Boss* b, unsigned long long now) {
    game::WorldTransform t{};
    if (!g_boss.bt.entity || g_boss.max <= 0 || g_boss.life < 0 || g_boss.life > g_boss.max || !game::GetWorldTransform(g_boss.bt.entity, &t)) return;
    b->flags |= net::Boss::kFound;
    b->key = g_boss.key, b->id = g_boss.id, b->life = g_boss.life, b->max = g_boss.max;
    for (int k = 0; k < 3; ++k) b->pos[k] = static_cast<float>(t.pos[k]);
    b->move = g_move, b->move_no = g_move_no, b->move_ms = g_move ? static_cast<std::uint32_t>(now - g_move_ms) : 0;
    std::memcpy(b->rot, t.rot, sizeof(b->rot));
}

// Everyone, in the dev edition: the guests' is for the host while its own player is out (BossRulesLook).
// Host: its fight's status every net::kBossEveryMs while it is on, and for net::kBossTailMs after it ends (so the
// guests see the end).
void TellBoss(std::uint64_t bits, unsigned long long now) {
    static bool s_was = false;
    static unsigned long long s_end_ms = 0, s_pub_ms = 0;
    if (!session::Active() || (session::MyPlayer() != 0 && !kDevTools)) {
        s_was = false, s_end_ms = 0;
        return;
    }
    const bool fight = (bits & (kBossBattle | kInCombatCatcher)) != 0;
    if (fight) s_was = true, s_end_ms = 0;
    else if (s_was) s_was = false, s_end_ms = now;
    if (!fight && (!s_end_ms || now - s_end_ms > net::kBossTailMs)) return;
    if (now - s_pub_ms < net::kBossEveryMs) return;
    s_pub_ms = now;
    net::Boss b;
    b.flags = (fight ? net::Boss::kFight : 0) | (bits & kBossBattle ? net::Boss::kBossBattle : 0) |
              (bits & kInCombatCatcher ? net::Boss::kInCombatCatcher : 0) |
              (bits & kAfterBeatBoss ? net::Boss::kAfterBeatBoss : 0);
    AddBoss(&b, now);
    if (session::MyPlayer() == 0) b.target = static_cast<std::uint8_t>(g_boss_target + 1);
    session::PublishBoss(b);
}

// Guest: the host's status next to this world's boss, on a change of its flags, boss or life, and every 5 s.
void GuestBoss(const double* me, std::uint64_t bits, unsigned long long now) {
    static net::Boss s_last;
    static bool s_have = false, s_quiet_logged = false;
    static unsigned long long s_seen_ms = 0, s_status_ms = 0;
    if (!session::Active() || session::MyPlayer() <= 0) {
        s_have = false, g_host_boss_ms = 0;
        return;
    }
    net::Boss h;
    if (!session::TakeHostBoss(&h)) {
        if (s_have && (s_last.flags & net::Boss::kFight) && !s_quiet_logged && now - s_seen_ms > 5000) {
            LOG("[boss] the host's status stopped 5 s ago, its fight still on then (a cutscene or a load there?)");
            s_quiet_logged = true;
        }
        return;
    }
    s_seen_ms = now, s_quiet_logged = false;
    g_host_boss = h, g_host_boss_ms = now;
    const bool found = (h.flags & net::Boss::kFound) != 0;
    const bool changed = !s_have || h.flags != s_last.flags || (found && (h.key != s_last.key || h.life != s_last.life));
    s_last = h, s_have = true;
    if (!changed && now - s_status_ms < 5000) return;
    s_status_ms = now;
    char host[200] = "no boss known";
    if (found)
        std::snprintf(host, sizeof(host), "%s %016llX life %.0f/%.0f (%.1f %%) at %.0f %.0f %.0f", KeyText(h.key).c_str(),
                      static_cast<unsigned long long>(h.id), h.life, h.max, h.max > 0 ? h.life * 100.0 / h.max : 0.0,
                      h.pos[0], h.pos[1], h.pos[2]);
    char here[240] = "no boss here";
    game::WorldTransform t{};
    if (g_boss.bt.entity && g_boss.max > 0) {
        const bool have_t = game::GetWorldTransform(g_boss.bt.entity, &t);
        const double hp[3] = {h.pos[0], h.pos[1], h.pos[2]};
        char apart[32] = "";
        if (found && have_t) std::snprintf(apart, sizeof(apart), ", %.0f m apart", Dist(t.pos, hp));
        std::snprintf(here, sizeof(here), "%s %016llX life %.0f/%.0f (%.1f %%)%s, %.0f m from you",
                      !found ? KeyText(g_boss.key).c_str() : g_boss.key == h.key ? "the same boss" : ("another boss " + KeyText(g_boss.key)).c_str(),
                      static_cast<unsigned long long>(g_boss.id), g_boss.life, g_boss.max,
                      g_boss.life * 100.0 / g_boss.max, apart, have_t ? Dist(t.pos, me) : -1.0);
    }
    LOG("[boss] the host's fight: %s; its boss %s. Here: fight %s; %s", BitsText(BitsOfFlags(h.flags)).c_str(), host,
        BitsText(bits).c_str(), here);
}

void BossTick(const double* me, void* local_entity, std::uint64_t state_lo, unsigned long long now) {
    const std::uint64_t bits = state_lo & kFightBits;
    if constexpr (kDevTools)
        for (const net::Boss& b : session::TakeGuestBosses()) {
            const double at[3] = {b.pos[0], b.pos[1], b.pos[2]};
            if (b.flags & net::Boss::kFound && b.max > 0) g_boss_memory.Partner(b.key, at, b.life / b.max, now);
        }
    LocalBoss(me, local_entity, bits, now);
    TellBoss(bits, now);
    GuestBoss(me, bits, now);
}

// This world's loaded MULEs (the DSBanditManager pool), as match candidates; `ents` holds each one's entity.
void MuleCandidates(std::vector<net::EnemyCandidate>* out, std::vector<void*>* ents) {
    void* mgr = Rd<void*>(game::Get().bandit_manager, 0);
    if (!mgr) return;
    const int n = Rd<int>(mgr, kMuleCount);
    const char* arr = Rd<const char*>(mgr, kMuleArray);
    for (int i = 0; arr && i < n && i < 2048; ++i) {
        const char* r = arr + std::size_t(i) * kMuleSize;
        if (Rd<std::int64_t>(r, 8) == -1) continue;
        void* ent = Rd<void*>(r, kMuleEntity);
        if (!ent) continue;
        const Who w = Identify(ent);
        net::EnemyCandidate c;
        c.uuid = w.uuid_raw, c.has_uuid = w.has_uuid, c.cid = w.cid_raw, c.has_cid = w.has_cid;
        c.has_pos = w.have_pos;
        for (int k = 0; k < 3; ++k) c.pos[k] = w.pos[k];
        out->push_back(c);
        ents->push_back(ent);
    }
}

// F12 runs on the render thread. Only the game thread touches entities or sends messages.
std::atomic<int> g_probe_request{0};
struct Probe {
    void* entity = nullptr;
    void* ai = nullptr;
    void* controller = nullptr;
    std::uint64_t id = 0;
    std::array<std::uint8_t, 16> uuid{};
    game::WorldTransform original{}, target{};
    ULONGLONG start = 0;
    bool attempted = false, moved = false;
    unsigned releases = 0;
    int activity = 0;  // LowComponent::SetActivityState can take ownership away from us
};
Probe g_probe;

bool SendActivity(void* entity, void* table) {
    struct alignas(16) Message { void* table; std::uint8_t handled; };
    static_assert(sizeof(Message) == 16);
    Message msg{table, 0};
    __try {
        // Mode 0 already dispatches to the scene and then the entity.
        reinterpret_cast<void(__fastcall*)(void*, void*, int)>(game::Get().entity_send_msg)(entity, &msg, 0);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

int Flag(void* base, std::size_t off) {
    std::uint8_t value{};
    return base && game::ReadMemory(static_cast<char*>(base) + off, &value, 1) ? value : -1;
}

// ---- The boss's moves (boss-sync.md, sections 8 and 9) ----
// Every move is a "gesture" of its DSNpcGestureComponent, started in one place, asked for by its AI. Its name's hash is the same in every
// game. Each one is logged. A guest's boss is refused its own and does the host's, at the host's boss's place, with its life.
// In the dev edition the same can be tried alone: this fight's last minute is played to the boss as if a host sent it.
constexpr std::size_t kGestureSet = 0x50, kGestureNow = 0x58, kGestureHash = 0x20;
constexpr double kBossFollowM = 200.0;  // farther apart they are two fights
constexpr unsigned long long kBossFreshMs = 1500, kBossMoveOverMs = 500, kBossTapeMs = 60000;
using GestureStartFn = void(__fastcall*)(void* comp, void* set, void* gesture);
GestureStartFn g_gesture_start = nullptr;
using GestureStopFn = void(__fastcall*)(void* comp);
GestureStopFn g_gesture_stop = nullptr;
std::atomic<bool> g_boss_probe_ask{false};
std::atomic<void*> g_held_comp{nullptr};  // the boss's component while it follows: its own AI starts nothing
std::atomic<unsigned> g_refused{0}, g_unstopped{0};

// On the thread of the boss's AI. A refused AI asks again a little later.
void __fastcall GestureStartDetour(void* comp, void* set, void* gesture) {
    if (comp && comp == g_held_comp.load()) {
        ++g_refused;
        return;
    }
    g_gesture_start(comp, set, gesture);
}

// A refused step of its AI ends with "stop the move" (0x1C4FAA0), which cut the host's move off after 0.2 s (2026-12-27 21:35:04).
void __fastcall GestureStopDetour(void* comp) {
    if (comp && comp == g_held_comp.load()) {
        ++g_unstopped;
        return;
    }
    g_gesture_stop(comp);
}

// Its AI also changes the boss's place by itself: up to 75 m from the host's for a frame (2026-12-31 00:07:27). A boss that follows is
// told that it stands there already, so that step of the AI is over at once.
using SkillFn = void(__fastcall*)(void* skill, void* a, void* b, void* c);
SkillFn g_skill_teleport = nullptr;
std::atomic<void*> g_held_entity{nullptr};
std::atomic<unsigned> g_stayed{0};
void __fastcall SkillTeleportDetour(void* skill, void* a, void* b, void* c) {
    void* const held = g_held_entity.load();
    game::WorldTransform at{};
    if (held && Rd<void*>(Rd<void*>(skill, 0x38), 0x8) == held && game::GetWorldTransform(held, &at) &&
        game::WriteMemory(static_cast<char*>(skill) + 0x48, at.pos, sizeof(at.pos)))
        ++g_stayed;
    g_skill_teleport(skill, a, b, c);
}

bool StopGesture(void* comp) {
    __try {
        g_gesture_stop(comp);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool StartGesture(void* comp, void* set, void* gesture) {
    __try {
        g_gesture_start(comp, set, gesture);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Every move of the component: f(set, gesture, hash), until it returns true.
template <class F>
bool EachGesture(void* comp, F f) {
    void* res = Rd<void*>(comp, 0x30);
    for (int s = 0; res && s < std::min(Rd<int>(res, 0x20), 64); ++s) {
        void* set = Rd<void*>(Rd<char*>(res, 0x28) + s * 8, 0);
        for (int g = 0; set && g < std::min(Rd<int>(set, 0x20), 128); ++g) {
            void* gesture = Rd<void*>(Rd<char*>(set, 0x28) + g * 8, 0);
            if (gesture && f(set, gesture, Rd<unsigned>(gesture, kGestureHash))) return true;
        }
    }
    return false;
}

// Three axes at right angles again, after a step from one rotation towards another.
void MakeRotation(float* r) {
    const auto unit = [](float* v) {
        const float n = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (n > 1e-4f) v[0] /= n, v[1] /= n, v[2] /= n;
    };
    float *x = r, *y = r + 3, *z = r + 6;
    unit(z);
    const float d = x[0] * z[0] + x[1] * z[1] + x[2] * z[2];
    for (int k = 0; k < 3; ++k) x[k] -= d * z[k];
    unit(x);
    y[0] = z[1] * x[2] - z[2] * x[1], y[1] = z[2] * x[0] - z[0] * x[2], y[2] = z[0] * x[1] - z[1] * x[0];
}

struct BossMoves {
    void* entity = nullptr;
    std::uint64_t id = 0;
    void* comp = nullptr;
    void* now = nullptr;  // the gesture it plays
} g_moves;

struct BossFollow {
    bool on = false, off = false;       // off: something failed, not again with this boss
    unsigned long long killed_ms = 0;   // when the deadly hit was given here
    unsigned no = 0, want = 0;          // the host's move last looked at; one still to start here (0: none)
    void* ours = nullptr;               // the last move started for the host
    unsigned long long want_ms = 0, over_ms = 0, low_ms = 0, line = 0;  // over_ms: since when the host's plays no move and this one does
    unsigned started = 0, cut = 0, stopped = 0, unknown = 0;
    double far_m = 0;
    double stood[3]{};                  // where it was left the last frame
    unsigned jumps = 0;                 // it was elsewhere the next one
    double given_back = 0;              // life the host's boss still had after 2 s: hits that count here only
} g_follow;

struct TapeFrame { unsigned long long ms; net::Boss b; };
std::vector<TapeFrame> g_tape;           // dev edition, alone: this fight's last minute
unsigned long long g_tape_from = 0;      // when it began to be played back; 0: not
std::size_t g_tape_at = 0;

// `back`: its own AI goes on with it, so a move of ours that still plays is closed; nothing else would (2026-12-27 22:01:28: it looped
// for 34 s, until the load).
void EndFollow(const char* why, bool back = false) {
    g_held_comp = nullptr, g_held_entity = nullptr, g_kept_alive = nullptr;
    if (back && g_follow.on && g_follow.ours && Rd<void*>(g_moves.comp, kGestureNow) == g_follow.ours) StopGesture(g_moves.comp);
    if (g_follow.on)
        LOG("[boss] follow: off (%s): %u moves done, %u cut the one before, %u stopped with the host's, %u unknown here, its AI refused %u starts and %u stops, at most %.1f m off; %u jumps of its own, %u kept from it, %.0f life given back", why,
            g_follow.started, g_follow.cut, g_follow.stopped, g_follow.unknown, g_refused.load(), g_unstopped.load(), g_follow.far_m, g_follow.jumps, g_stayed.load(), g_follow.given_back);
    g_follow.on = false, g_follow.want = 0;
}

// One frame of the boss doing what `h` says. `life`: its life too (not when the fight's own tape is played).
void FollowBoss(const net::Boss& h, bool life, unsigned long long now) {
    BossFollow& f = g_follow;
    BossMoves& m = g_moves;
    game::WorldTransform at{};
    if (!game::GetWorldTransform(m.entity, &at)) return;
    const double to[3] = {h.pos[0], h.pos[1], h.pos[2]};
    const double apart = Dist(at.pos, to);
    Gauges g{};
    const bool gauge = ReadGauges(g_boss.bt.dmg, &g) && (g.flags[0] & 1) && g.max[0] > 0;
    // Beaten, here or there: its own AI has it back, so its end plays.
    if (gauge && g.cur[0] <= 0) return EndFollow("it is beaten here");
    if (life && h.life <= 0) {
        if (f.on && kDevTools) {
            selfcheck::Auto("boss-guest-hits", f.given_back < g.max[0] * 0.05f, "%.1f %% of its life was taken here only and given back", f.given_back * 100.0 / g.max[0]);
            if (f.jumps || g_stayed)
                selfcheck::Auto("boss-place", !f.jumps, "the boss left the host's place by itself %u times, %u times it was kept from it", f.jumps, g_stayed.load());
        }
        EndFollow("the host's is beaten");
        // Again after 2 s: a boss may not die in the middle of some moves.
        if (gauge && (!f.killed_ms || now - f.killed_ms > 2000) && apart <= kBossFollowM) {
            f.killed_ms = now;
            LOG("[boss] follow: the host's boss is beaten: the deadly hit %s here (life was %.0f/%.0f)",
                KillBt(g_boss.bt.dmg, g.max[0], at.pos) ? "is given" : "FAILED", g.cur[0], g.max[0]);
        }
        return;
    }
    if (!f.on) {
        if (apart > kBossFollowM) return;
        f = {};
        f.on = true, f.no = h.move_no - 1, f.line = now, g_refused = 0, g_unstopped = 0, g_stayed = 0;
        g_held_comp = m.comp, g_held_entity = m.entity;
        if (life) g_kept_alive = g_boss.bt.dmg;
        LOG("[boss] follow: on, the host's boss stands %.1f m from this one, does %08X, life %.1f %%", apart, h.move, h.max > 0 ? h.life * 100.0 / h.max : 0.0);
    } else {
        f.far_m = std::max(f.far_m, apart);
        f.jumps += Dist(at.pos, f.stood) > 3;
    }
    if (h.move_no != f.no) {
        f.no = h.move_no;
        // One that is nearly over is not started any more; the next one is.
        f.want = h.move_ms < 3000 ? h.move : 0, f.want_ms = now - h.move_ms;
    }
    if (f.want) {
        void *set = nullptr, *gesture = nullptr;
        if (!EachGesture(m.comp, [&](void* s, void* g, unsigned hash) { return hash == f.want ? (set = s, gesture = g, true) : false; })) {
            ++f.unknown;
            LOG("[boss] follow: this boss has no move %08X", f.want);
        } else if ((m.now && !StopGesture(m.comp)) || !StartGesture(m.comp, set, gesture)) {  // one not closed first leaves its switches on: a loop
            EndFollow("starting a move failed");
            f.off = true;
            return;
        } else {
            ++f.started, f.cut += m.now != nullptr, f.ours = gesture;
            LOG("[boss] follow: move %08X started, %llu ms after the host's%s", f.want, now - f.want_ms, m.now ? ", over the one before" : "");
        }
        f.want = 0;
    }
    // The host's was cut off, or is over: so is this one, a moment later if it does not end by itself.
    if (h.move || f.want || !m.now) {
        f.over_ms = 0;
    } else if (!f.over_ms) {
        f.over_ms = now;
    } else if (now - f.over_ms > kBossMoveOverMs) {
        f.over_ms = 0, ++f.stopped;
        LOG("[boss] follow: move %08X stopped, the host's is over", g_move);
        if (!StopGesture(m.comp)) {
            EndFollow("stopping a move failed");
            f.off = true;
            return;
        }
    }
    // Its place at once (it changes place in jumps), its turning eased.
    float turn = 0;
    for (int k = 0; k < 9; ++k) turn = std::max(turn, std::fabs(h.rot[k] - at.rot[k]));
    if (apart > 0.05 || turn > 0.005f) {
        game::WorldTransform p = at;
        std::memcpy(p.pos, to, sizeof(to));
        const float part = apart > 3 ? 1.0f : 0.2f;
        for (int k = 0; k < 9; ++k) p.rot[k] += (h.rot[k] - p.rot[k]) * part;
        MakeRotation(p.rot);
        if (!game::PlaceEntity(m.entity, p)) {
            EndFollow("placing it failed");
            f.off = true;
            return;
        }
        at = p;
    }
    std::copy_n(at.pos, 3, f.stood);
    if (life && gauge && h.max > 0) {
        const float full = g.max[0], want = h.life / h.max * full;
        if (g.cur[0] > want + 1) {
            WriteGauge(g_boss.bt.dmg, 0, std::max(want, 1.0f));
            f.low_ms = 0;
        } else if (g.cur[0] < want - full * 0.02f) {  // your hits are on their way to the host; if they stay unknown there, they did not count
            if (!f.low_ms) f.low_ms = now;
            else if (now - f.low_ms > 2000) f.given_back += want - g.cur[0], WriteGauge(g_boss.bt.dmg, 0, want), f.low_ms = 0;
        } else {
            f.low_ms = 0;
        }
    }
    if (now - f.line >= 5000) {
        f.line = now;
        LOG("[boss] follow: %.2f m from the host's, turned %.2f off, does %08X (the host's %08X), %u moves done, refused %u, life %.1f %% (the host's %.1f %%)", apart, turn,
            g_move, h.move, f.started, g_refused.load(), g.max[0] > 0 ? g.cur[0] * 100.0 / g.max[0] : 0.0, h.max > 0 ? h.life * 100.0 / h.max : 0.0);
    }
}

// Dev edition, alone: keeps the fight's last minute, and plays it to the boss on the button.
void BossTapeTick(bool cutscene, unsigned long long now) {
    const bool alone = !session::PartnerConnected() && !cutscene;
    const bool ask = g_boss_probe_ask.exchange(false);
    if (g_tape_from) {
        const auto ms = now - g_tape_from;
        while (g_tape_at + 1 < g_tape.size() && g_tape[g_tape_at + 1].ms - g_tape[0].ms <= ms) ++g_tape_at;
        if (!alone || g_follow.off || g_tape_at + 1 >= g_tape.size()) {
            EndFollow("the test is over", true);
            feed::Post("Boss test over: it fights on by itself");
            g_tape_from = 0, g_tape.clear();
            return;
        }
        net::Boss h = g_tape[g_tape_at].b;
        h.move_ms += static_cast<std::uint32_t>(ms - (g_tape[g_tape_at].ms - g_tape[0].ms));
        FollowBoss(h, false, now);
        return;
    }
    if (!alone) {
        g_tape.clear();
    } else if (g_tape.empty() || now - g_tape.back().ms >= net::kBossEveryMs) {
        net::Boss b;
        AddBoss(&b, now);
        if (b.flags & net::Boss::kFound) g_tape.push_back({now, b});
        std::erase_if(g_tape, [&](const TapeFrame& t) { return now - t.ms > kBossTapeMs; });
    }
    if (!ask) return;
    if (!g_gesture_start || !g_gesture_stop || g_tape.size() < 2 || g_tape.back().b.move_no - g_tape.front().b.move_no < 3) {
        LOG("[boss] test: not possible: hook %d, %zu moments kept", g_gesture_start && g_gesture_stop, g_tape.size());
        feed::Post(alone ? "Boss test: let it attack a few times first" : "Boss test: only alone, outside cutscenes");
        return;
    }
    LOG("[boss] test: the last %.0f s of the fight are played to it, %u moves", (g_tape.back().ms - g_tape.front().ms) / 1000.0,
        g_tape.back().b.move_no - g_tape.front().b.move_no);
    feed::Post("Boss test: it does the last %.0f seconds again", (g_tape.back().ms - g_tape.front().ms) / 1000.0);
    g_tape_from = now, g_tape_at = 0;
}

void BossMovesTick(bool cutscene, unsigned long long now) {
    BossMoves& m = g_moves;
    const bool alive = g_boss.bt.entity && BtAlive(g_boss.bt);
    if (!alive || m.entity != g_boss.bt.entity || m.id != g_boss.id) {
        EndFollow("the boss is gone");
        m = {}, g_follow = {}, g_tape.clear(), g_tape_from = 0, g_move = 0;
        if (alive) {
            m.entity = g_boss.bt.entity, m.id = g_boss.id, m.comp = ComponentLike(m.entity, "DSNpcGestureComponent");
            std::string all;
            int n = 0;
            if (m.comp)
                EachGesture(m.comp, [&](void*, void*, unsigned hash) {
                    char h[12];
                    std::snprintf(h, sizeof h, " %08X", hash);
                    if (++n <= 200) all += h;
                    return false;
                });
            LOG("[boss] its moves: %d:%s", n, all.c_str());
        }
    }
    if (!m.comp) {
        if (g_boss_probe_ask.exchange(false)) feed::Post("Boss test: only in a boss fight");
        return;
    }
    void* playing = Rd<void*>(m.comp, kGestureNow);
    if (playing != m.now) {
        game::WorldTransform at{};
        game::GetWorldTransform(m.entity, &at);
        if (m.now) LOG("[boss] move %08X ended after %.1f s", g_move, (now - g_move_ms) / 1000.0);
        m.now = playing, g_move = playing ? Rd<unsigned>(playing, kGestureHash) : 0;
        if (playing) {
            ++g_move_no, g_move_ms = now;
            LOG("[boss] move %08X began, at %.1f %.1f %.1f%s", g_move, at.pos[0], at.pos[1], at.pos[2], g_follow.on ? " (followed)" : "");
        }
    }
    // Dev edition only, with the rest of the shared boss: without that a guest's grenades do nothing to it and it dies before the host's.
    if (kDevTools && session::Active() && session::MyPlayer() > 0) {
        const net::Boss& h = g_host_boss;
        constexpr std::uint8_t kBoth = net::Boss::kFight | net::Boss::kFound;
        const bool with = g_host_boss_ms && now - g_host_boss_ms < kBossFreshMs && (h.flags & kBoth) == kBoth && h.key == g_boss.key;
        if (!with || cutscene) EndFollow(cutscene ? "a cutscene" : "the host's fight is off", true);
        else if (g_gesture_start && g_gesture_stop && !g_follow.off) FollowBoss(h, true, now);
    } else if (kDevTools) {
        BossTapeTick(cutscene, now);
    } else {
        EndFollow("not a guest", true);
    }
}

// Whom the boss goes for: the host picks, the guests' boss goes for the same player (section 14).
struct BossAttention {
    Attention turns;
    Facing facing;
    int body = 0;                     // the slot it was given last, 0: you
    unsigned given = 0, answers = 0;  // how often it was given a body in this fight
    unsigned long long ms = 0;
} g_attention;

void EndTurn() {
    BossAttention& a = g_attention;
    if (a.body && a.facing.Known())
        selfcheck::Auto("boss-attention", a.facing.target() > a.facing.you(), "while it went for another player's body it faced them %.0f s and you %.0f s", a.facing.target(),
                        a.facing.you());
    if (a.body)
        LOG("[boss] attention: it asked for its target %u times in that turn, %u times in all for something it spits; faced them %.0f s, you %.0f s", bossaim::Answers() - a.answers,
            bossaim::Shots(), a.facing.target(), a.facing.you());
    a.facing = {}, a.answers = bossaim::Answers();
}

void BossAttentionTick(void* local_entity, bool cutscene, std::uint64_t bits, unsigned long long now) {
    BossAttention& a = g_attention;
    const int me = session::Active() ? session::MyPlayer() : -1;
    game::WorldTransform boss{}, you{};
    const bool fight = g_moves.comp && g_moves.entity && !cutscene && (bits & kInCombatCatcher) && me >= 0 && session::PartnerConnected() && local_entity &&
                       game::GetWorldTransform(g_moves.entity, &boss) && game::GetWorldTransform(local_entity, &you);
    int target = -1;
    double at[bodies::kSlots][3] = {};
    if (fight && me == 0) {
        unsigned can = 1;
        for (int player = 1; player < 4; ++player)
            if (const int slot = bodies::SlotOfPlayer(player + 1, 1); slot > 0 && slot < bodies::kSlots && swarmtargets::CanBeTarget(slot, now, at[slot])) can |= 1u << player;
        target = a.turns.Step(can, g_move_no, now);
    } else if (fight && g_follow.on && g_host_boss.target) {
        target = g_host_boss.target - 1;
    }
    int slot = target >= 0 && target != me ? bodies::SlotOfPlayer(target + 1, me + 1) : 0;
    if (slot >= bodies::kSlots || (slot && me > 0 && !swarmtargets::CanBeTarget(slot, now, at[slot]))) slot = 0;
    if (target != g_boss_target || slot != a.body) {
        EndTurn();
        if (target >= 0)
            LOG("[boss] attention: it goes for %s now%s", target == me ? "you" : session::DisplayName(target).c_str(),
                target != me && !slot ? ", whose body cannot be a target here: for you" : "");
        g_boss_target = target, a.body = slot, a.given += slot != 0;
    }
    if (!fight) {
        if (a.given >= 2 && !cutscene)
            selfcheck::Ask("boss-attention", "Did the giant BT go for each of you in turn, with its tar and blasts landing where the other player saw them too?");
        a = {};
        return bossaim::Set(nullptr);
    }
    if (slot) {
        bossaim::Aim aim;
        aim.body = game::BodyInSlot(slot), std::copy_n(at[slot], 3, aim.pos);
        aim.gesture = static_cast<const char*>(g_moves.comp);
        aim.ai = Rd<const char*>(ComponentLike(g_moves.entity, "AIIndividualComponent"), 0x50);
        bossaim::Set(&aim);
        if (a.ms) a.facing.Step(boss.pos, boss.rot + 3, at[slot], you.pos, std::min(now - a.ms, 1000ull) / 1000.0);
    } else {
        bossaim::Set(nullptr);
    }
    a.ms = now;
}

bool StillListed(const Probe& p) {
    void* mgr = Rd<void*>(game::Get().bandit_manager, 0);
    const auto count = Rd<int>(mgr, kMuleCount);
    const auto* list = Rd<const char*>(mgr, kMuleArray);
    for (int i = 0; list && i < count && i < 2048; ++i) {
        const auto* r = list + std::size_t(i) * kMuleSize;
        if (Rd<std::int64_t>(r, 8) == -1 || Rd<void*>(r, kMuleEntity) != p.entity) continue;
        if (Rd<std::uint64_t>(p.entity, kEntityId) != p.id) return false;
        const Who w = Identify(p.entity);
        return w.has_uuid && w.uuid_raw == p.uuid &&
               Rd<void*>(ComponentLike(p.entity, "AIIndividualComponent"), 0x50) == p.ai &&
               Rd<void*>(p.ai, 0xE10) == p.controller;
    }
    return false;
}

bool ProbeStanding(void* entity) {
    void* dmg = ComponentLike(entity, "BanditDamageComponent");
    Gauges gauges{};
    // MsgBoundToSequence sets +0x59. Fail closed if the component isn't readable.
    return Flag(dmg, 0x59) == 0 && ReadGauges(dmg, &gauges) && DefeatType(gauges) == 4;
}

void ProbeTick(void* me, ULONGLONG now) {
    const int request = g_probe_request.exchange(0);
    auto& p = g_probe;
    if (!p.entity && request != 1) return;
    const auto& a = game::Get();
    const auto state = game::ReadGameState();
    const bool safe = me && state.known && !state.loading && !state.cutscene && !game::PrivateRoom(state) &&
                      !(state.lo & ((1ull << 2) | (1ull << 30))) && !session::PartnerConnected();
    if (!p.entity) {
        game::WorldTransform player{};
        if (!safe || !a.entity_place || !a.entity_send_msg || !a.bandit_manager ||
            !a.mule_suspend_vtable || !a.mule_active_vtable || !game::GetWorldTransform(me, &player)) {
            LOG("[mule-test] skipped: solo free roam or required addresses unavailable");
            feed::Post("MULE test unavailable. Use solo free roam and check the log.");
            return;
        }
        std::vector<net::EnemyCandidate> candidates;
        std::vector<void*> entities;
        MuleCandidates(&candidates, &entities);
        double nearest = 60.0;
        Probe pick;
        for (std::size_t i = 0; i < entities.size(); ++i) {
            void* e = entities[i];
            const auto& c = candidates[i];
            game::WorldTransform t{};
            if (!c.has_uuid || c.uuid == decltype(p.uuid){} || !game::GetWorldTransform(e, &t)) continue;
            const double d = Dist(t.pos, player.pos);
            if (!(d < nearest) || !ProbeStanding(e)) continue;
            void* component = ComponentLike(e, "AIIndividualComponent");
            void* ai = Rd<void*>(component, 0x50);
            void* controller = Rd<void*>(ai, 0xE10);
            const auto id = Rd<std::uint64_t>(e, kEntityId);
            if (!id || id == ~0ull || !game::IsKindOf(ai, ".?AVDSAIIndividual@@") ||
                Flag(ai, 0x4F40) != 0 || Flag(controller, 8) != 1) {
                LOG("[mule-test] skipped %p component=%s AI=%s suspend=%d controller=%d", e,
                    game::ClassName(component), game::ClassName(ai), Flag(ai, 0x4F40), Flag(controller, 8));
                continue;
            }
            auto* low = static_cast<char*>(ComponentLike(e, "BanditLowComponent"));
            int activity{};
            if (!low || !game::ReadMemory(low + 0x380, &activity, sizeof(activity))) continue;
            nearest = d;
            pick = {e, ai, controller, id, c.uuid, t, t, now};
            pick.activity = activity;
        }
        if (!pick.entity) {
            LOG("[mule-test] no eligible standing MULE within 60 m (%zu loaded)", entities.size());
            feed::Post("No eligible MULE within 60 m.");
            return;
        }
        const bool sent = SendActivity(pick.entity, a.mule_suspend_vtable);
        const int suspend = Flag(pick.ai, 0x4F40), enabled = Flag(pick.controller, 8);
        LOG("[mule-test] suspend %s distance=%.1f sent=%d flags 0/1 -> %d/%d",
            Hex(pick.uuid.data(), 16).c_str(), nearest, sent, suspend, enabled);
        if (suspend != 1) {
            feed::Post("MULE suspend was not confirmed. No movement requested.");
            return;
        }
        p = pick;
        if (sent && enabled == 0) return;
        // Partial transition: release immediately without placing the entity.
        p.start = now - kLeaseMs;
    }

    if (!StillListed(p)) {
        LOG("[mule-test] identity changed or unloaded, no further engine calls");
        p = {};
        return;
    }
    const int suspended = Flag(p.ai, 0x4F40);
    if (suspended == 0) {
        LOG("[mule-test] engine resumed before release");
        p = {};
        return;
    }
    auto* low = static_cast<char*>(ComponentLike(p.entity, "BanditLowComponent"));
    int activity{};
    if (suspended != 1 || !low || !game::ReadMemory(low + 0x380, &activity, sizeof(activity)) ||
        activity != p.activity || Flag(ComponentLike(p.entity, "BanditDamageComponent"), 0x59) != 0) {
        LOG("[mule-test] activity changed, sequence bound or state unreadable. No release sent");
        feed::Post("MULE test interrupted. Check the log and reload if still frozen.");
        p = {};
        return;
    }
    game::WorldTransform at{};
    const bool have = game::GetWorldTransform(p.entity, &at);
    const bool canMove = safe && !p.releases && have && Flag(p.controller, 8) == 0 &&
                         ProbeStanding(p.entity) && Dist(at.pos, p.original.pos) < 2.0;
    const auto elapsed = now - p.start;
    const auto action = NextProbeAction(elapsed, canMove && request != 2, p.attempted, p.moved);
    if (action == ProbeAction::nudge) {
        p.attempted = true;
        p.target = at;
        p.target.pos[0] += 0.5;
        p.moved = game::PlaceEntity(p.entity, p.target);
        LOG("[mule-test] %llu ms pre-move drift=%.3f m, nudge +0.5 m X accepted=%d",
            elapsed, Dist(at.pos, p.original.pos), p.moved);
    } else if (action == ProbeAction::restore) {
        const bool restored = game::PlaceEntity(p.entity, p.original);
        LOG("[mule-test] %llu ms target error=%.3f m, restore accepted=%d",
            elapsed, Dist(at.pos, p.target.pos), restored);
        p.moved = false;
    } else if (action == ProbeAction::release) {
        if (canMove && p.moved) {
            game::PlaceEntity(p.entity, p.original);
            p.moved = false;
        }
        const bool sent = SendActivity(p.entity, a.mule_active_vtable);
        const int flag = Flag(p.ai, 0x4F40), enabled = Flag(p.controller, 8);
        LOG("[mule-test] %llu ms active sent=%d flags=%d/%d pre-release error=%.3f m",
            elapsed, sent, flag, enabled, have ? Dist(at.pos, p.original.pos) : -1.);
        if (flag == 1 && ++p.releases < 3) return;
        feed::Post(flag == 0 && enabled == 1 ? "MULE test ended. AI active." : "MULE release unconfirmed. Reload your save.");
        p = {};
    }
}

void LogPartnerDefeat(int p, const net::EnemyDefeat& d, const std::vector<net::EnemyCandidate>& here,
                      const std::vector<void*>& ents) {
    char cid[12] = "-", where[64] = "position unknown", what[240];
    if (d.flags & net::EnemyDefeat::kHasCid) std::snprintf(cid, sizeof(cid), "%08X", d.cid);
    if (d.flags & net::EnemyDefeat::kHasPos)
        std::snprintf(where, sizeof(where), "at %.1f %.1f %.1f", d.pos[0], d.pos[1], d.pos[2]);
    std::snprintf(what, sizeof(what), "%s %s a %s (%s), uuid %s, cid %s, %s", PlayerText(p).c_str(),
                  d.type == 0 ? "killed" : "knocked out", FamilyName(d.family), kDefeats[d.type <= 4 ? d.type : 4],
                  d.flags & net::EnemyDefeat::kHasUuid ? HexBytes(d.uuid.data(), 16).c_str() : "-", cid, where);
    if (d.family == net::EnemyFamily::mech) {
        const bool wait = g_outcomes && d.type == 0 && (d.flags & net::EnemyDefeat::kHasUuid);
        LOG("[enemy] sync: %s; here: %s", what, wait ? "to be destroyed as soon as it is loaded" : "log only");
        if (wait) WaitForMech(g_waiting_mechs, {d.uuid, p, d.event, GetTickCount64()});
        return;
    }
    if (d.family != net::EnemyFamily::mule) {  // a BT is found by its own name
        ++g_counts.not_looked;
        LOG("[enemy] sync: %s; here: %s", what,
            d.family == net::EnemyFamily::other ? NearestBt(d).c_str() : "not looked up");
        if (d.family == net::EnemyFamily::other) NoteBtKills(p, d);
        return;
    }
    const net::EnemyMatchResult m = net::MatchEnemy(d, here);
    switch (m.kind) {
        case net::EnemyMatch::match: ++g_counts.match; break;
        case net::EnemyMatch::too_far: ++g_counts.too_far; break;
        case net::EnemyMatch::cid_only: ++g_counts.cid_only; break;
        default: ++g_counts.none; break;
    }
    if (m.index < 0) {
        LOG("[enemy] sync: %s; here: %s among %zu loaded MULE(s) (not loaded here, or another identity in this world)",
            what, net::EnemyMatchName(m.kind), here.size());
        if (g_outcomes && d.type <= 3) AddPending(p, d);  // it may load within the remaining budget
        return;
    }
    void* ent = ents[static_cast<std::size_t>(m.index)];
    Gauges g{};
    void* dmg = ComponentLike(ent, "DamageComponent");
    const bool gauges = dmg && ReadGauges(dmg, &g);
    const int state = gauges ? DefeatType(g) : 4;
    const net::EnemyCandidate& c = here[static_cast<std::size_t>(m.index)];
    // The same MULE, but where this world's AI took it (test 12-12 11:51: two MULEs chased the host ~300 m from
    // their camp; on the guest they were still near it, "too far", and never fell). Same identity: moved to where the
    // partner dropped it, then knocked out there, so it lies where they left it.
    std::string moved;
    const bool far_identity = m.kind == net::EnemyMatch::too_far && (d.flags & net::EnemyDefeat::kHasUuid) &&
                              (d.flags & net::EnemyDefeat::kHasPos);
    if (far_identity && g_outcomes && gauges && state == 4 && !g_cutscene_now && CanPrepareHit() &&
        PendingAlive(d.since_ms, GetTickCount64())) {
        game::WorldTransform wt{};
        if (game::GetWorldTransform(ent, &wt)) {
            for (int k = 0; k < 3; ++k) wt.pos[k] = d.pos[k];
            moved = game::PlaceEntity(ent, wt) ? " (moved here from where this world's AI had it)" : " (the move FAILED)";
        }
    }
    const std::string outcome = (m.kind == net::EnemyMatch::match || far_identity) && (d.flags & net::EnemyDefeat::kHasUuid)
                                    ? ApplyOutcome(p, d, ent, gauges ? dmg : nullptr, state, g_cutscene_now) + moved
                                    : std::string("not applied: not the same enemy");
    if (outcome.starts_with("not applied yet") || outcome.starts_with("not applied: no damage component") ||
        outcome.starts_with("not applied: a cutscene"))
        AddPending(p, d);
    LOG("[enemy] sync: %s; here: %s (uuid %s, cid %08X), %.1f m away, %s, gauges [%s]; %s", what,
        net::EnemyMatchName(m.kind), c.has_uuid ? HexBytes(c.uuid.data(), 16).c_str() : "-", c.cid, m.distance,
        state == 4 ? "standing" : kDefeats[state], gauges ? GaugeText(g).c_str() : "?", outcome.c_str());
}

// Game thread, every 100 ms while pending. Wait for a loaded, standing MULE and a
// template is known. Dropped once the MULE is down here, or after kPendingMs.
void RetryPending(unsigned long long now) {
    static unsigned long long s_ms = 0;
    if (g_pending.empty() || !g_outcomes || now - s_ms < kRetryMs) return;
    // Nothing is given in a cutscene: that time does not count (2026-12-24 02:26:21: dropped in one, the MULE stayed up here and
    // its cargo fell a second time).
    if (g_cutscene_now)
        for (auto& p : g_pending) p.d.since_ms += std::min(now - s_ms, 2 * kRetryMs);
    s_ms = now;
    // A second local copy can create the template while this game is running.
    static ULONGLONG last_load = 0;
    if (!g_have_tmpl && now - last_load >= 500) {
        last_load = now;
        LoadTemplate();
    }
    std::vector<net::EnemyCandidate> here;
    std::vector<void*> ents;
    if (CanPrepareHit() && !g_cutscene_now) MuleCandidates(&here, &ents);
    for (auto it = g_pending.begin(); it != g_pending.end();) {
        const std::string key = HexBytes(it->d.uuid.data(), 16);
        if (!PendingAlive(it->d.since_ms, now) || !session::PlayerConnected(it->player)) {
            LOG("[enemy] sync: %s's knock-out of MULE %s could not be given here within %llu s: dropped",
                PlayerText(it->player).c_str(), key.c_str(), kPendingMs / 1000);
            it = g_pending.erase(it);
            continue;
        }
        if (!CanPrepareHit() || g_cutscene_now) { ++it; continue; }
        const net::EnemyMatchResult m = net::MatchEnemy(it->d, here);
        if (m.index < 0 || (m.kind != net::EnemyMatch::match &&
            !(m.kind == net::EnemyMatch::too_far && (it->d.flags & net::EnemyDefeat::kHasPos)))) {
            ++it;
            continue;
        }
        void* ent = ents[static_cast<std::size_t>(m.index)];
        void* dmg = ComponentLike(ent, "DamageComponent");
        Gauges g{};
        if (!dmg || !ReadGauges(dmg, &g)) { ++it; continue; }  // simplified (far): later
        const int state = DefeatType(g);
        const std::string outcome = state == 4 ? ApplyOutcome(it->player, it->d, ent, dmg, state, false)
                                               : std::string("already down here");
        LOG("[enemy] sync: %s's knock-out of MULE %s tried again %.3f s later: %s", PlayerText(it->player).c_str(),
            key.c_str(), (now - it->d.since_ms) / 1000.0, outcome.c_str());
        it = g_pending.erase(it);
    }
}

// M1b camp alerts (spec 7, "camp_alert"): a partner's camp on Alert, with that partner and you both within 150 m of
// it, is set to Alert here with the game's own NpcCP_SetForceAlertCP (aimed at you, this world's player). Never
// lowers a phase. Track each reporting player separately until all calm or disconnect.
constexpr double kAlertNearM = 150.0;
std::unordered_map<std::string, AlertSources> g_alert_forced;  // kind + UUID
unsigned g_alerts_n = 0;

bool CallForceAlert(const std::uint8_t* uuid) {
    __try {
        reinterpret_cast<void(__fastcall*)(const void*)>(game::Get().cp_force_alert)(uuid);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Each player's newest position (NotePartnerPos), for aiming a camp's alert at the player whose alarm it is.
struct PartnerPos {
    double pos[3];
    unsigned long long at;
};
PartnerPos g_partner_pos[4] = {};

// NpcCP_SetForceAlertCP aims the camp at this world's player: it finds the camp in one of two lists (the globals its
// two `mov rax, [rip+x]` read, at +4 and +0x5E; list at +0x130, count at +0x128, entries with the camp's uuid at
// +0xD0/+0xD8 and -1 at +8 for a free one), takes the camp's alert block (entry+0x100), writes the player's position
// at block+0x1A8 and copies it to block+0x1C0 (0x1BD4580 on block+0x180). Both positions are set to `pos` here, so
// the camp's MULEs head for the partner who set off the alarm. 2026-12-11 21:15 (owner): "all mules ran straight to
// me and ignored him". [I] that the members read the target from there.
bool AimCamp(const std::uint8_t* uuid, const double* pos) {
    __try {
        const auto fn = static_cast<const std::uint8_t*>(game::Get().cp_force_alert);
        std::uint64_t lo, hi;
        std::memcpy(&lo, uuid, 8);
        std::memcpy(&hi, uuid + 8, 8);
        for (const std::size_t at : {std::size_t(4), std::size_t(0x5E)}) {
            if (fn[at] != 0x48 || fn[at + 1] != 0x8B || fn[at + 2] != 0x05) continue;
            std::int32_t disp;
            std::memcpy(&disp, fn + at + 3, 4);
            const char* mgr = *reinterpret_cast<char* const*>(fn + at + 7 + disp);
            if (!mgr) continue;
            char* const* list = *reinterpret_cast<char* const* const*>(mgr + 0x130);
            const int n = *reinterpret_cast<const int*>(mgr + 0x128);
            for (int i = 0; list && i < n && i < 4096; ++i) {
                char* e = list[i];
                if (!e || *reinterpret_cast<std::int64_t*>(e + 8) == -1) continue;
                if (*reinterpret_cast<std::uint64_t*>(e + 0xD0) != lo || *reinterpret_cast<std::uint64_t*>(e + 0xD8) != hi)
                    continue;
                char* block = *reinterpret_cast<char**>(e + 0x100);
                if (!block) return false;
                std::memcpy(block + 0x1A8, pos, 24);
                std::memcpy(block + 0x1C0, pos, 24);
                return true;
            }
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void MaybeForceAlert(int p, const net::EnemyCamp& rc, const std::string& uuid, const char* which, const double* me,
                     bool have_me, unsigned long long now) {
    const auto key = std::string(which) + uuid;
    const bool alert = rc.phase == 4 && rc.loaded && rc.dist_dm <= kAlertNearM * 10;
    if (auto it = g_alert_forced.find(key); it != g_alert_forced.end()) {
        it->second.Observe(p, rc.phase == 4 && rc.loaded);
        if (!it->second.mask) g_alert_forced.erase(it);
        return;
    }
    if (!alert || !g_camp_alert || g_cutscene_now || !have_me || g_alert_forced.size() >= 512) return;
    // ForceAlert defaults to targeting this game's player. Wait for a recent
    // pose instead of redirecting to a previous occupant of this slot.
    const PartnerPos& pp = g_partner_pos[p];
    if (!FreshAlertPose(pp.at, now)) return;
    const auto local = g_camps.find(key);
    if (local == g_camps.end()) return;
    const Camp& c = local->second;
    if (!c.loaded || !c.have_pos || Dist(c.pos, me) > kAlertNearM || c.phase >= 3) return;
    g_alert_forced[key].Observe(p, true);
    const bool ok = CallForceAlert(rc.uuid.data());
    if (!ok) g_camp_alert = false;
    else ++g_alerts_n;
    if (ok) feed::Post("%s set off a MULE camp's alarm: on alert here too", session::DisplayName(p).c_str());
    else feed::Post("Wilder Together: shared camp alarms off (a fault, see the log)");
    const char* aim = !ok ? "" : AimCamp(rc.uuid.data(), pp.pos) ? ", aimed at them"
                                                         : ", aimed at you (the camp's alert block not found)";
    LOG("[enemy] sync: %s's %s camp %s is on Alert with them %.0f m from it; here it was %s, you %.0f m from it: %s%s",
        PlayerText(p).c_str(), which, uuid.c_str(), rc.dist_dm / 10.0, c.phase >= 0 && c.phase <= 4 ? kPhases[c.phase] : "?",
        Dist(c.pos, me), ok ? "SET TO ALERT here (the game's force-alert called)"
                            : "FAULT in the game's force-alert: camp alert sharing turned off for this game run", aim);
}

// ---- BT boss areas: BTs that catch a player start one; it starts for the others near it too (boss-sync.md section 5) ----
// Each world still runs its own boss. Observing and replaying the start by the area's own name is from Stranded Together 2 by
// TrollTaylor (GPL-3.0; Bosses and SetArea in native/mod/features/enemies.cpp); which starts are shared, and the game's own
// "may start" test, are ours.
constexpr std::size_t kAreaCount = 0x10, kAreaList = 0x18, kAreaOn = 0x20;                 // the catcher manager
constexpr std::size_t kAreaGuid = 0x10, kAreaPos = 0x20, kAreaRadius = 0x108, kAreaFlags = 0x114, kAreaWalkedInAt = 0x185;
constexpr double kAreaJoinM = 150.0, kAreaLogM = 300.0;
BossAreas g_areas;                      // game thread only
std::string g_area_by[4];               // who reported which, for the log

// -1: the call failed (then the sharing goes off).
int AreaReady(void* area) {
    const auto fn = reinterpret_cast<bool(__fastcall*)(void*)>(game::Get().boss_area_ready);
    __try {
        return fn(area) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}
bool StartArea(const std::array<std::uint8_t, 16>& guid) {
    const auto fn = reinterpret_cast<void(__fastcall*)(const void*)>(game::Get().boss_area_start);
    __try {
        fn(guid.data());
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void PartnerArea(int p, const net::Enemies& e) {
    const net::EnemyCamp* a = !e.camps.empty() && e.camps[0].kind == net::kCampArea ? &e.camps[0] : nullptr;
    static const char* const kStarts[] = {"BTs caught them", "they walked into it", "a story boss"};
    const std::string now = a ? HexBytes(a->uuid.data(), 16) + ", " + kStarts[a->phase] : "";
    if (now != g_area_by[p]) {
        LOG("[area] %s's boss area: %s%s", PlayerText(p).c_str(), a ? now.c_str() : "none any more",
            a && a->phase != net::kAreaCaught ? " (not started for others)" : "");
        g_area_by[p] = now;
    }
    g_areas.Report(p, a && a->phase == net::kAreaCaught ? &a->uuid : nullptr);
}

// Game thread, 4 times a second, also in a cutscene (then nothing is started).
void AreaTick(const double* me, const game::GameState& gs, unsigned long long now, unsigned long long since_faint) {
    static unsigned long long s_ms = 0;
    if (now - s_ms < 250) return;
    s_ms = now;
    const char* mgr = Rd<const char*>(game::Get().catcher_manager, 0);
    if (!mgr) return;
    const void* on = Rd<const void*>(mgr, kAreaOn);
    using Guid = std::array<std::uint8_t, 16>;
    static const void* s_on = nullptr;
    if (on && on != s_on) {
        g_my_area = {.uuid = Rd<Guid>(on, kAreaGuid), .kind = net::kCampArea, .loaded = true};
        g_my_area.phase = gs.cutscene || gs.lo & kBossBattle ? net::kAreaStory
                          : Rd<std::uint8_t>(on, kAreaWalkedInAt)  ? net::kAreaWalkedIn
                                                                : net::kAreaCaught;
        LOG("[area] boss area %s is on here (%s)", HexBytes(g_my_area.uuid.data(), 16).c_str(),
            g_my_area.phase == net::kAreaStory ? "story" : g_my_area.phase == net::kAreaWalkedIn ? "walked in" : "caught, or started for a partner");
        g_report_dirty = true;
    } else if (!on && s_on) {
        LOG("[area] boss area %s is over here", HexBytes(g_my_area.uuid.data(), 16).c_str());
        g_my_area = {.kind = 0};
        g_report_dirty = true;
    } else if (on && gs.lo & kBossBattle && g_my_area.phase != net::kAreaStory) {  // it turned out to be one
        g_my_area.phase = net::kAreaStory;
        g_report_dirty = true;
    }
    s_on = on;
    if (on) g_areas.Mine(g_my_area.uuid);

    static std::unordered_set<std::string> s_seen;  // each area once per game run, so two players' logs can be compared
    const int n = Rd<int>(mgr, kAreaCount);
    const char* list = Rd<const char*>(mgr, kAreaList);
    const bool may = g_outcomes && !on && !gs.cutscene && !game::PrivateRoom(gs) && !(gs.lo & kBossBattle) && since_faint > 10000 &&
                     game::Get().boss_area_start && game::Get().boss_area_ready;
    for (int i = 0; list && i < n && i < 1024; ++i) {
        void* a = Rd<void*>(list, std::size_t(i) * 8);
        if (!a) continue;
        struct { double v[3]; } at = Rd<decltype(at)>(a, kAreaPos);
        const double d = Dist(at.v, me);
        if (!(d <= kAreaLogM)) continue;
        const Guid guid = Rd<Guid>(a, kAreaGuid);
        const std::string name = HexBytes(guid.data(), 16);
        if (s_seen.insert(name).second)
            LOG("[area] boss area %s at %.0f %.0f %.0f, %.0f m from you, radius %.0f, flags %s", name.c_str(), at.v[0], at.v[1], at.v[2], d,
                Rd<float>(a, kAreaRadius), Hex(static_cast<char*>(a) + kAreaFlags, 5).c_str());
        if (!may || d > kAreaJoinM) continue;
        for (BossAreas::One& o : g_areas.list) {
            if (o.done || o.guid != guid) continue;
            static std::string s_refused;
            const int ready = AreaReady(a);
            if (ready == 0) {  // asked again as long as the partner is in it
                if (s_refused != name) LOG("[area] boss area %s is on for a partner; the game does not let it start here now", name.c_str());
                s_refused = name;
                return;
            }
            o.done = true, s_refused.clear();
            const bool ok = ready > 0 && StartArea(guid);
            const bool started = ok && Rd<void*>(mgr, kAreaOn) == a;
            LOG("[area] boss area %s, on for a partner, %.0f m from you: %s", name.c_str(), d,
                started ? "STARTED here too" : ok ? "the game did not start it" : "FAULT, shared enemies off for this game run");
            if (!ok) g_outcomes = false;
            int by = 0;
            while (by < 3 && !(o.who >> by & 1)) ++by;
            if (started) feed::Post("BTs caught %s: the boss is here too", session::DisplayName(by).c_str());
            return;
        }
    }
}

void LogPartnerCamps(int p, const net::Enemies& e, const double* me, bool have_me, unsigned long long now) {
    for (const net::EnemyCamp& rc : e.camps) {
        if (rc.kind == net::kCampArea) continue;  // PartnerArea
        const std::string uuid = HexBytes(rc.uuid.data(), 16);
        const char* which = rc.kind == 2 ? "mech" : "MULE";
        MaybeForceAlert(p, rc, uuid, which, me, have_me, now);
        auto& seen = g_partner_camps[p];
        const auto key = std::string(which) + uuid;
        const auto it = seen.find(key);
        const bool known = it != seen.end();
        if (known && it->second == rc.phase) continue;
        if (known || seen.size() < 512) seen[key] = rc.phase;
        const auto local = g_camps.find(key);
        char here[160];
        if (local == g_camps.end()) {
            std::snprintf(here, sizeof(here), "not in this world's %s camp list", which);
        } else {
            const Camp& c = local->second;
            std::snprintf(here, sizeof(here), "%s, members %d, %s, %.0f m from you",
                          c.phase >= 0 && c.phase <= 4 ? kPhases[c.phase] : "?", c.members,
                          c.loaded ? "loaded" : "not loaded", c.have_pos && have_me ? Dist(c.pos, me) : -1.0);
        }
        char members[16] = "?";
        if (rc.members != 255) std::snprintf(members, sizeof(members), "%u", rc.members);
        LOG("[enemy] sync: %s's %s camp %s: %s%s (members %s, %s, %.0f m from them); here: %s", PlayerText(p).c_str(),
            which, uuid.c_str(), known ? "now " : "", kPhases[rc.phase], members,
            rc.loaded ? "loaded" : "not loaded", rc.dist_dm / 10.0, here);
    }
}

// Game thread: every partner's newest report, matched against this world (log only).
// ---- Takedowns from behind (docs/re/takedown.md): the partner's body plays its half from the animation values it gets anyway. The MULE's
// half is started by the choking player's own state, so here it is started from the message, by the same function of the MULE. ----
using ChokeFn = bool(__fastcall*)(void* dmg, bool side);
ChokeFn g_choke = nullptr;
struct Choke {
    void* dmg = nullptr;
    void* entity = nullptr;
    std::uint64_t id = 0;
    std::array<std::uint8_t, 16> uuid{};
    int player = -1;  // who chokes it; -1: you
    unsigned long long since = 0, off = 0;  // off: since when the mark is gone again
    bool seen = false;  // the MULE had the mark
};
std::vector<Choke> g_chokes;  // game thread only
struct ChokeStart {
    void* dmg;
    bool side;
};
ChokeStart g_choke_ring[8];
unsigned g_choke_ring_n = 0;             // under g_ring_lock
unsigned long long g_rope_tag_ms[4]{};   // when each player's body last had the tag of the Strand around someone
constexpr std::uint32_t kRopeTag = 133;  // the tag your own choke state waits for (0x10414B5)
constexpr unsigned long long kChokeLateMs = 1500, kChokeStartMs = 1000, kChokeMaxMs = 15000;

bool __fastcall ChokeDetour(void* dmg, bool side) {  // maybe on a job thread
    const bool began = g_choke(dmg, side);
    if (!began) return false;
    AcquireSRWLockExclusive(&g_ring_lock);
    if (g_choke_ring_n < std::size(g_choke_ring)) g_choke_ring[g_choke_ring_n++] = {dmg, side};
    ReleaseSRWLockExclusive(&g_ring_lock);
    return true;
}

int StartChoke(void* dmg, bool side) {  // 1 it began, 0 the MULE does not take it now, -1 a fault
    __try {
        return g_choke(dmg, side) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

bool LetGo(void* dmg) {
    __try {
        reinterpret_cast<void(__fastcall*)(void*)>(game::Get().bandit_let_go)(dmg);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool HasRopeTag(void* body) {
    __try {
        return reinterpret_cast<bool(__fastcall*)(void*, std::uint32_t)>(game::Get().anim_tag_active)(body, kRopeTag);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool IsChoked(const std::array<std::uint8_t, 16>& uuid) {
    return std::any_of(g_chokes.begin(), g_chokes.end(), [&](const Choke& c) { return c.uuid == uuid; });
}

void PartnerChoke(int p, const net::EnemyDefeat& d, const std::vector<net::EnemyCandidate>& here, const std::vector<void*>& ents,
                  unsigned long long now) {
    const std::string id = HexBytes(d.uuid.data(), 16);
    if (d.type == net::kLetGo) {
        const auto it = std::find_if(g_chokes.begin(), g_chokes.end(), [&](const Choke& c) { return c.player == p && c.uuid == d.uuid; });
        if (it == g_chokes.end()) return;
        LOG("[choke] %s let go of MULE %s: here too (%d)", PlayerText(p).c_str(), id.c_str(), !Choked(it->dmg) || LetGo(it->dmg));
        g_chokes.erase(it);
        return;
    }
    if (!g_outcomes || !g_choke || !game::Get().bandit_let_go || g_cutscene_now || now - d.since_ms > kChokeLateMs) return;
    const net::EnemyMatchResult m = net::MatchEnemy(d, here);
    void* ent = m.kind == net::EnemyMatch::match ? ents[static_cast<std::size_t>(m.index)] : nullptr;
    void* dmg = ent ? ComponentLike(ent, "BanditDamageComponent") : nullptr;
    Gauges g{};
    if (!dmg || !ReadGauges(dmg, &g) || DefeatType(g) != 4 || Choked(dmg)) {
        LOG("[choke] %s chokes MULE %s: not shown here (%s%s)", PlayerText(p).c_str(), id.c_str(), net::EnemyMatchName(m.kind),
            dmg ? ", down or choked already" : "");
        return;
    }
    game::WorldTransform t{};
    if (m.distance > 1 && game::GetWorldTransform(ent, &t)) {  // to where they hold it
        for (int k = 0; k < 3; ++k) t.pos[k] = d.pos[k];
        game::PlaceEntity(ent, t);
    }
    const int began = StartChoke(dmg, d.type == net::kChokeOther);
    LOG("[choke] %s chokes MULE %s, told %llu ms after it began, %.1f m from its place there: %s", PlayerText(p).c_str(), id.c_str(),
        now - d.since_ms, m.distance, began > 0 ? "the MULE here was given it" : began ? "FAULT" : "the MULE here did not take it");
    if (began > 0) g_chokes.push_back({dmg, ent, Rd<std::uint64_t>(ent, kEntityId), d.uuid, p, now});
    else selfcheck::Auto("choke-mule", false, "the MULE did not take the choke (%d)", began);
    if (began < 0) g_choke = nullptr;
}

void ChokeTick(const double* me, unsigned long long now) {
    ChokeStart began[std::size(g_choke_ring)];
    AcquireSRWLockExclusive(&g_ring_lock);
    const unsigned n = std::exchange(g_choke_ring_n, 0u);
    std::copy_n(g_choke_ring, n, began);
    ReleaseSRWLockExclusive(&g_ring_lock);
    for (unsigned i = 0; i < n; ++i) {
        void* ent = Rd<void*>(began[i].dmg, kDmgEntity);
        const Who w = ent ? Identify(ent) : Who{};
        LOG("[choke] you choke MULE %s, side %d", w.uuid.c_str(), began[i].side);
        if (!w.has_uuid) continue;
        ReportDefeat(w, true, "Bandit", began[i].side ? net::kChokeOther : net::kChoke, now);
        g_chokes.push_back({began[i].dmg, ent, Rd<std::uint64_t>(ent, kEntityId), w.uuid_raw, -1, now});
    }
    const int mine = session::MyPlayer();
    for (int p = 0; p < 4; ++p) {
        void* body = p != mine && mine >= 0 && session::PlayerConnected(p) ? game::BodyInSlot(bodies::SlotOfPlayer(p + 1, mine + 1)) : nullptr;
        if (body && game::Get().anim_tag_active && HasRopeTag(body)) g_rope_tag_ms[p] = now;
    }
    std::erase_if(g_chokes, [&](Choke& c) {
        if (Rd<std::uint64_t>(c.entity, kEntityId) != c.id || Rd<void*>(c.dmg, kDmgEntity) != c.entity) return true;
        const std::string id = HexBytes(c.uuid.data(), 16), by = c.player < 0 ? "you" : PlayerText(c.player);
        Gauges g{};
        const bool down = ReadGauges(c.dmg, &g) && DefeatType(g) != 4, on = Choked(c.dmg);
        c.seen |= on;
        c.off = on ? 0 : c.off ? c.off : now;
        if (c.player < 0) {
            if (down) return true;
            if (on || now - c.off < 300 || (!c.seen && now - c.since < kChokeStartMs)) return false;
            const Who w = Identify(c.entity);
            LOG("[choke] you let go of MULE %s after %llu ms", id.c_str(), now - c.since);
            ReportDefeat(w, true, "Bandit", net::kLetGo, now);
            return true;
        }
        if (!down && !c.seen && now - c.since < kChokeStartMs) return false;
        const bool gone = !session::PlayerConnected(c.player) || now - c.since > kChokeMaxMs;
        if (!down && on && !gone) return false;
        if (on && !down) LetGo(c.dmg);
        const bool tag = now - g_rope_tag_ms[c.player] <= now - c.since + kChokeLateMs;
        LOG("[choke] MULE %s, choked by %s: over after %llu ms, %s; it was held here %d, their body had the Strand around it %d", id.c_str(),
            by.c_str(), now - c.since, down ? "knocked out" : gone ? "let go (they left, or too long)" : "it ended by itself", c.seen, tag);
        selfcheck::Auto("choke-mule", c.seen, "a MULE choked by another player %s", c.seen ? "was held in this game too" : "was not held in this game");
        selfcheck::Auto("choke-body", tag, "the body of who choked it %s the Strand's tag", tag ? "had" : "never had");
        game::WorldTransform t{};
        if (c.seen && down && game::GetWorldTransform(c.entity, &t) && Dist(t.pos, me) < 40)
            selfcheck::Ask("choke-mule", "Did you see %s choke the MULE from behind, and the MULE struggle?", session::DisplayName(c.player).c_str());
        return true;
    });
}

void ReceiveReports(const double* me, bool have_me, unsigned long long now) {
    const int mine = session::MyPlayer();
    std::vector<net::EnemyCandidate> here;
    std::vector<void*> ents;
    bool collected = false;
    unsigned connected = 0;
    for (int p = 0; p < 4; ++p) {
        if (p != mine && session::PlayerConnected(p)) connected |= 1u << p;
        else {
            g_partner_pos[p] = {};
            g_partner_camps[p].clear();
            g_areas.Report(p, nullptr);
            g_area_by[p].clear();
        }
    }
    for (auto it = g_alert_forced.begin(); it != g_alert_forced.end();) {
        if (!it->second.Keep(connected)) it = g_alert_forced.erase(it);
        else ++it;
    }
    for (int p = 0; p < 4; ++p) {
        if (p == mine) continue;
        net::Enemies e;
        if (!session::TakePartnerEnemies(p, &e)) continue;
        for (auto it = e.defeats.rbegin(); it != e.defeats.rend(); ++it) {  // oldest first
            if (!g_dedup.First(p, it->event)) continue;
            if (!PendingAlive(it->since_ms, GetTickCount64())) {
                LOG("[enemy] sync: event %u already expired in mailbox", it->event);
                continue;
            }
            if constexpr (!kDevTools)
                if (it->type > 4) continue;
            if (!collected) MuleCandidates(&here, &ents), collected = true;
            if (it->type > 4) PartnerChoke(p, *it, here, ents, GetTickCount64());
            else LogPartnerDefeat(p, *it, here, ents);
        }
        if (connected & (1u << p)) LogPartnerCamps(p, e, me, have_me, now), PartnerArea(p, e);
    }
    const SyncCounts& c = g_counts;
    if (now - g_counts_ms >= 60000 && (c.match || c.too_far || c.cid_only || c.none || c.not_looked)) {
        g_counts_ms = now;
        LOG("[enemy] sync so far: partners' MULE knock-outs found here as the same enemy %u, same identity too far %u, "
            "same content id only %u, nothing with that identity %u; other enemies not looked up %u; confirmed here %u "
            "(knock-out sharing %s); camps set to Alert here %u (%s)",
            c.match, c.too_far, c.cid_only, c.none, c.not_looked, g_applied_n, g_outcomes ? "on" : "off", g_alerts_n,
            g_camp_alert ? "on" : "off");
    }
}

// ---- MULE positions (net/mules.hpp, enemy-sync-spec.md "Positions"): every MULE is run by the player nearest to it;
// in the other games its AI stays awake and it is eased to where it stands in the runner's world. ----
struct Followed {
    int index = -1;  // its record in the pool
    void* entity = nullptr;
    void* dmg = nullptr;
    std::uint64_t id = 0;
    int runner = -1;
    unsigned long long since = 0;  // when it became the runner here
    std::array<MuleClaim, 4> claims;
    std::array<WalkTrack, 4> tracks{};
    double placed[3]{};
    bool measured = false;
    void* gesture = nullptr;  // its DSNpcGestureComponent
    WalkOrder order;
    Obeys obeys;
    void* mech = nullptr;  // a mech's Low component; null for a MULE
    unsigned long long first = 0;
    FollowCheck check;
    double goal[3]{};
    LureClaim lure;                // it noticed a hologram of yours
    unsigned long long drawn = 0;  // since when its runner claims it for a hologram
};
std::map<std::array<std::uint8_t, 16>, Followed> g_mules;
struct FellAt {
    double pos[3];
    unsigned long long ms;  // when last seen with an empty gauge
    int type;               // kDefeats
};
std::map<std::array<std::uint8_t, 16>, FellAt> g_fallen;  // FallenMule
constexpr double kFollowWithin = 300.0;

double Heading(const game::WorldTransform& t) { return std::atan2(t.rot[4], t.rot[3]); }

// ---- Its own walk (docs/re/mule-walk.md). The game's AI writes one movement command, its body object +0x120, and the MULE's ground
// mover reads it in two updates a frame: it picks the walk, its speed and its turns from it. For a followed MULE ours stands there
// while the mover reads, and the AI's own is put back at once: the AI never sees it, and nothing is left when an order ends. ----
constexpr std::size_t kMoverEntity = 0x48, kMoverController = 0xC10, kMoverBodySlot = 0x170, kControllerUpdateSlot = 0x30;
constexpr std::size_t kBodyCommand = 0x120, kEntityPlace = 0xE8;
constexpr unsigned long long kOrderMs = 250;  // an order not renewed for this long is over
#pragma pack(push, 1)
struct MoveCommand {
    double to[3];         // +0x00 the last point of the path
    double goal[3];       // +0x18
    float length;         // +0x30 of the path, m
    std::uint32_t x34;
    float face;           // +0x38 the way to face, or kNoFace: as it walks
    std::uint8_t x3C[8];
    float turn_speed;     // +0x44 rad/s
    std::uint32_t x48;
    float turn;           // +0x4C from its heading to the way it is to walk
    std::uint32_t x50;
    float path_turn;      // +0x54 the same for the path further on
    std::uint8_t x58[0x30];
    double target[3];     // +0x88 where it is to end up, or kNoPoint: it goes by `velocity`
    std::uint8_t xA0[8];
    double target_ahead[3];  // +0xA8 where it is to be a little before that, or kNoPoint
    double look_at[3];    // +0xC0 what to face, or kNoPoint: the way it walks
    std::uint8_t xD8[0x28];
    float velocity[4];    // +0x100 m/s, in the world
    std::uint8_t x110[4];
    float speed;          // +0x114 m/s
    std::uint8_t x118[0x0C];
    float wanted;         // +0x124 m/s: the walk is picked by this one
    std::uint8_t x128[0xF4];
    std::uint8_t flags;   // +0x21C
    std::uint8_t flags2;  // +0x21D
};
#pragma pack(pop)
static_assert(offsetof(MoveCommand, target) == 0x88 && offsetof(MoveCommand, target_ahead) == 0xA8 &&
              offsetof(MoveCommand, look_at) == 0xC0 && offsetof(MoveCommand, velocity) == 0x100);
static_assert(offsetof(MoveCommand, face) == 0x38 && offsetof(MoveCommand, turn) == 0x4C && offsetof(MoveCommand, speed) == 0x114 &&
              offsetof(MoveCommand, wanted) == 0x124 && offsetof(MoveCommand, flags) == 0x21C);
constexpr std::uint8_t kCmdWalk = 1, kCmdTurn = 8;       // flags
constexpr std::uint8_t kCmdStopsAtEnd = 2, kCmdSharpStart = 8;  // flags2
constexpr float kNoFace = -3.4028235e38f;
constexpr double kNoPoint = std::numeric_limits<float>::max();  // the game's own (0x2451E0); its test 0x374EB0

struct GivenOrder {
    void* entity = nullptr;
    WalkOrder order;
    double height = 0, facing = 0;  // its owner's
};
SRWLOCK g_orders_lock = SRWLOCK_INIT;  // the movers run on the game's worker threads
std::array<GivenOrder, 64> g_orders;
std::atomic<int> g_orders_n{0};
std::atomic<unsigned long long> g_orders_ms{0};
std::atomic<unsigned> g_by_graph{0}, g_by_matching{0}, g_other_mover{0};  // the commands read, by animation controller
std::atomic<void*> g_other_vtable{nullptr};  // of the last controller that is neither, for its name

void GiveOrders(const std::vector<GivenOrder>& list) {
    AcquireSRWLockExclusive(&g_orders_lock);
    const int n = static_cast<int>(std::min(list.size(), g_orders.size()));
    std::copy_n(list.begin(), n, g_orders.begin());
    g_orders_n = n, g_orders_ms = GetTickCount64();
    ReleaseSRWLockExclusive(&g_orders_lock);
}

bool OrderFor(void* mover, GivenOrder* out) {
    if (!g_orders_n.load(std::memory_order_relaxed) || GetTickCount64() - g_orders_ms.load(std::memory_order_relaxed) > kOrderMs)
        return false;
    void* entity = Rd<void*>(mover, kMoverEntity);
    bool found = false;
    AcquireSRWLockShared(&g_orders_lock);
    for (int i = 0; entity && i < g_orders_n && !found; ++i)
        if (g_orders[i].entity == entity) *out = g_orders[i], found = true;
    ReleaseSRWLockShared(&g_orders_lock);
    return found;
}

// The command this mover reads, or null: another animation controller than the two that were read, or no AI body.
MoveCommand* CommandOf(void* mover) {
    void* vtable = Rd<void*>(Rd<void*>(mover, kMoverController), 0);
    const void* update = Rd<void*>(vtable, kControllerUpdateSlot);
    const bool matching = update && update == game::Get().npc_mover_matching;
    if (!matching && (!update || update != game::Get().npc_mover_graph)) {
        ++g_other_mover, g_other_vtable = vtable;
        return nullptr;
    }
    void* get = Rd<void*>(Rd<void*>(mover, 0), kMoverBodySlot);
    if (!get) return nullptr;
    __try {
        char* body = reinterpret_cast<char*(__fastcall*)(void*)>(get)(mover);
        if (!body) return nullptr;
        ++(matching ? g_by_matching : g_by_graph);
        return reinterpret_cast<MoveCommand*>(body + kBodyCommand);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

// As the game's own walk (AISkillDSWalk, 0x1C59840) and wait (AISkillDSWait, 0x1C56440) write it. The graph controller walks by the
// turn and the speed, the motion matching one by the velocity, as on a far walk (0x1C5B325): no target, nothing to look at.
void WriteCommand(MoveCommand& c, const GivenOrder& g, const game::WorldTransform& at) {
    const double heading = Heading(at);
    c.flags &= ~(kCmdWalk | kCmdTurn);
    c.turn_speed = 0;
    std::fill_n(c.target, 3, kNoPoint), std::fill_n(c.target_ahead, 3, kNoPoint), std::fill_n(c.look_at, 3, kNoPoint);
    std::fill_n(c.velocity, 4, 0.0f);
    if (g.order.step == Step::turn) {
        c.flags |= kCmdTurn;
        c.face = static_cast<float>(TurnBy(1.5707963267948966, g.facing));  // the game counts from +y
    } else if (g.order.step == Step::walk) {
        const double dx = g.order.to[0] - at.pos[0], dy = g.order.to[1] - at.pos[1];
        const double turn = TurnBy(heading, std::atan2(dy, dx));
        c.flags |= kCmdWalk;
        c.flags2 &= ~(kCmdStopsAtEnd | kCmdSharpStart);
        c.to[0] = c.goal[0] = g.order.to[0], c.to[1] = c.goal[1] = g.order.to[1], c.to[2] = c.goal[2] = g.height;
        c.length = static_cast<float>(std::hypot(dx, dy));
        c.face = kNoFace;
        c.turn = c.path_turn = static_cast<float>(turn);
        c.turn_speed = static_cast<float>(std::clamp(4 * turn, -3.0, 3.0));
        c.speed = c.wanted = static_cast<float>(g.order.speed);
        if (c.length > 0) {
            c.velocity[0] = static_cast<float>(dx / c.length * g.order.speed);
            c.velocity[1] = static_cast<float>(dy / c.length * g.order.speed);
        }
    }
}

// The AI's own values back, only those WriteCommand touches: the mover changes others itself.
void PutBack(MoveCommand& c, const MoveCommand& own) {
    std::copy_n(own.to, 3, c.to), std::copy_n(own.goal, 3, c.goal);
    c.length = own.length, c.face = own.face, c.turn_speed = own.turn_speed, c.turn = own.turn, c.path_turn = own.path_turn;
    c.speed = own.speed, c.wanted = own.wanted;
    std::copy_n(own.target, 3, c.target), std::copy_n(own.target_ahead, 3, c.target_ahead);
    std::copy_n(own.look_at, 3, c.look_at), std::copy_n(own.velocity, 4, c.velocity);
    const std::uint8_t f = kCmdWalk | kCmdTurn, f2 = kCmdStopsAtEnd | kCmdSharpStart;
    c.flags = (c.flags & ~f) | (own.flags & f), c.flags2 = (c.flags2 & ~f2) | (own.flags2 & f2);
}

using MoverFn = void(__fastcall*)(void* mover, void* msg);
MoverFn g_mover_update = nullptr, g_mover_animated = nullptr;

void RunMover(MoverFn original, void* mover, void* msg) {
    GivenOrder g;
    MoveCommand own;
    game::WorldTransform at{};
    MoveCommand* c = OrderFor(mover, &g) ? CommandOf(mover) : nullptr;
    if (!c || !game::ReadMemory(c, &own, sizeof(own)) || !game::ReadMemory(static_cast<char*>(g.entity) + kEntityPlace, &at, 60)) {
        original(mover, msg);
        return;
    }
    WriteCommand(*c, g, at);
    original(mover, msg);
    PutBack(*c, own);
}
void __fastcall MoverUpdateDetour(void* mover, void* msg) { RunMover(g_mover_update, mover, msg); }
void __fastcall MoverAnimatedDetour(void* mover, void* msg) { RunMover(g_mover_animated, mover, msg); }

// Both updates or none: with one alone the mover would pick a walk from our command and move by the AI's.
bool g_orders_on = false;
void InstallOrders() {
    const auto& a = game::Get();
    if (a.npc_mover_update && a.npc_mover_animated && a.npc_mover_graph && a.npc_mover_matching)
        g_orders_on = hooks::Create("npc_mover_update", a.npc_mover_update, &MoverUpdateDetour, &g_mover_update) &&
                      hooks::Create("npc_mover_animated", a.npc_mover_animated, &MoverAnimatedDetour, &g_mover_animated);
    LOG("[mule] followed MULEs %s", g_orders_on ? "are told to walk to their place" : "are only pulled to their place: an address is missing");
}

// A mech goes along with the MULEs (docs/re/mech-sync.md) when the game walks it as it walks them: the ground mover, with one of the two
// controllers that read our command. Otherwise why not, once for each.
bool CanWalk(const Mech& m, const std::array<std::uint8_t, 16>& uuid) {
    void* mover = ComponentLike(m.entity, "Mover");
    const bool ground = mover && game::IsClass(mover, "DSNpcGroundMover");
    void* controller = ground ? Rd<void*>(mover, kMoverController) : nullptr;
    const void* update = Rd<void*>(Rd<void*>(controller, 0), kControllerUpdateSlot);
    if (g_orders_on && update && (update == game::Get().npc_mover_graph || update == game::Get().npc_mover_matching)) return true;
    static std::set<std::array<std::uint8_t, 16>> s_told;
    if (s_told.size() < 500 && s_told.insert(uuid).second)
        LOG("[mech] mech %s stays in each world on its own: mover %s, controller %s%s", HexBytes(uuid.data(), 16).c_str(),
            mover ? game::ClassName(mover) : "none", controller ? game::ClassName(controller) : "none", g_orders_on ? "" : ", no walk orders");
    return false;
}
// Up and on its own feet: +0x380 is 1 from its start (0x1907BB0), 2 while it is stunned, 3 destroyed. And here for a while: one that is
// just being printed is left alone.
bool MechWalks(const Followed& f, const Gauges& g, unsigned long long now) {
    return (g.flags[0] & 1) && g.cur[0] > 0 && Rd<int>(f.mech, 0x380) == 1 && now - f.first >= 10000;
}

// Another player names one near you that you have not, for 10 s, while there are mechs here and no MULEs: the worlds' mechs have
// other names.
void CheckNames(int p, const net::Mules& got, const double* me, unsigned long long now) {
    static std::array<unsigned long long, 4> s_since{};
    int mechs = 0;
    for (const auto& [uuid, f] : g_mules) {
        if (!f.mech) return;
        mechs += now - f.first >= 10000;
    }
    const auto unknown = std::find_if(got.list.begin(), got.list.end(), [&](const net::MulePos& m) {
        const double at[3] = {m.pos[0], m.pos[1], m.pos[2]};
        return Dist(at, me) < 100 && !g_mules.contains(m.uuid);
    });
    if (!mechs || unknown == got.list.end()) return void(s_since[p] = 0);
    if (!s_since[p]) s_since[p] = now;
    if (now - s_since[p] >= 10000)
        selfcheck::Auto("mech-follow", false, "player %d has %s near you, no mech here has that name (%d here)", p,
                        HexBytes(unknown->uuid.data(), 16).c_str(), mechs);
}

// ---- MULEs and mechs that noticed a hologram of yours (docs/re/decoy-sync.md, "Enemies"). Its AI keeps what it noticed in a set:
// AIIndividual +0x4FD0 the DSAINoticeAndKnowledge, +0x260 the set (+0x28 count, +0x30 array of {int count, int room, entries*}), an entry
// 0xD0 bytes: +0xB8 the content id of what it noticed, +0xC8 bit 0 in use. Only read. ----
struct Lured {
    std::uint64_t content = 0;
    unsigned long long since = 0;
    double from = 0, now = 0;  // metres from the hologram: when it noticed, and last
};
std::map<std::array<std::uint8_t, 16>, Lured> g_lured;

// -1: what it noticed can't be read.
int Noticed(void* entity, std::uint64_t content) {
    void* mind = Rd<void*>(Rd<void*>(ComponentLike(entity, "AIIndividualComponent"), 0x50), 0x4FD0);
    if (!mind || !game::IsKindOf(mind, ".?AVDSAINoticeAndKnowledge@@")) return -1;
    struct Group {
        int count, room;
        const char* entries;
    };
    const auto* groups = Rd<const Group*>(mind, 0x260 + 0x30);
    const int n = Rd<int>(mind, 0x260 + 0x28);
    if (!groups || n < 0 || n > 255) return -1;
    for (int i = 0; i < n; ++i) {
        const Group g = Rd<Group>(groups, i * sizeof(Group));
        for (int k = 0; g.entries && k < std::min(g.count, 64); ++k) {
            const char* e = g.entries + std::size_t(k) * 0xD0;
            if ((Rd<std::uint8_t>(e, 0xC8) & 1) && Rd<std::uint64_t>(e, 0xB8) == content) return 1;
        }
    }
    return 0;
}

void NoticeHolograms(unsigned long long now) {
    struct Stood {  // one hologram of yours
        double pos[3]{};
        unsigned long long near_ms = 0;  // so long an awake one was within 10 m
        bool noticed = false, unread = false, there = false;
    };
    static std::map<std::uint64_t, Stood> s_stood;
    static unsigned long long s_ms = 0;
    const std::vector<decoys::Yours> yours = decoys::YourHolograms();
    if ((yours.empty() && s_stood.empty()) || now - s_ms < 300) return;
    const unsigned long long step = std::min(now - s_ms, 1000ull);
    s_ms = now;
    for (auto& [id, s] : s_stood) s.there = false;
    for (const decoys::Yours& y : yours) {
        Stood& s = s_stood[y.content];
        std::copy_n(y.pos, 3, s.pos), s.there = true;
    }
    std::vector<net::EnemyCandidate> who;
    std::vector<void*> ents;
    if (!yours.empty()) MuleCandidates(&who, &ents);
    if (!yours.empty())
        for (const Mech& m : LoadedMechs()) {
            const Who w = Identify(m.entity);
            net::EnemyCandidate c;
            c.uuid = w.uuid_raw, c.has_uuid = w.has_uuid, c.has_pos = w.have_pos;
            for (int k = 0; k < 3; ++k) c.pos[k] = static_cast<float>(w.pos[k]);
            who.push_back(c), ents.push_back(m.entity);
        }
    std::set<std::array<std::uint8_t, 16>> still;
    std::set<std::uint64_t> near_one;
    for (std::size_t i = 0; i < ents.size(); ++i) {
        const net::EnemyCandidate& c = who[i];
        if (!c.has_uuid || c.uuid == decltype(c.uuid){} || !c.has_pos || Rd<void*>(ents[i], 0x80)) continue;  // or in a vehicle
        const double at[3] = {c.pos[0], c.pos[1], c.pos[2]};
        for (const decoys::Yours& y : yours) {
            const double d = Dist(at, y.pos);
            if (d > 150 || still.contains(c.uuid)) continue;
            Stood& s = s_stood[y.content];
            const int is = Noticed(ents[i], y.content);
            if (is <= 0) {
                if (d < 10 && ProbeStanding(ents[i])) near_one.insert(y.content), s.unread |= is < 0;
                continue;
            }
            still.insert(c.uuid);
            Lured& l = g_lured[c.uuid];
            if (l.content != y.content) {
                l = {y.content, now, d, d};
                const auto f = g_mules.find(c.uuid);
                LOG("[decoy] %s noticed your hologram %u, %.1f m from it; %s", HexBytes(c.uuid.data(), 16).c_str(), y.id, d,
                    f == g_mules.end() ? "shared with nobody" : f->second.runner == session::MyPlayer() ? "you run it already"
                                                                                          : "taken over from its runner");
            }
            l.now = d;
            if (!std::exchange(s.noticed, true)) selfcheck::Auto("decoy-noticed", true, "an enemy %.1f m away noticed your hologram", d);
        }
    }
    std::erase_if(g_lured, [&](const auto& x) {
        if (still.contains(x.first)) return false;
        LOG("[decoy] %s is done with your hologram after %.1f s: it was %.1f m from it, now %.1f m", HexBytes(x.first.data(), 16).c_str(),
            (now - x.second.since) / 1000.0, x.second.from, x.second.now);
        return true;
    });
    for (std::uint64_t id : near_one) s_stood[id].near_ms += step;
    std::erase_if(s_stood, [](const auto& x) {
        const Stood& s = x.second;
        if (s.there) return false;
        if (!s.noticed && s.near_ms >= 5000)
            selfcheck::Auto("decoy-noticed", false, "an awake enemy stood within 10 m of your hologram for %.0f s, %s", s.near_ms / 1000.0,
                            s.unread ? "and what it noticed can't be read" : "and none noticed it");
        return true;
    });
}

void SyncMules(const double* me, unsigned long long now, unsigned long long since_faint) {
    static unsigned long long s_scan = 0, s_sent = 0, s_log = 0;
    static double s_frame = 0;
    static unsigned s_moves = 0, s_jumps = 0, s_refused = 0, s_turns = 0;
    static double s_worst = 0;
    const int mine = session::MyPlayer();
    if (!g_outcomes || mine < 0 || mine > 3 || !session::PartnerConnected()) {
        g_mules.clear();
        g_fallen.clear();
        g_orders_n = 0;
        return;
    }
    void* mgr = Rd<void*>(game::Get().bandit_manager, 0);
    const char* arr = mgr ? Rd<const char*>(mgr, kMuleArray) : nullptr;
    const int n = arr ? std::min(Rd<int>(mgr, kMuleCount), 2048) : 0;
    if (now - s_scan >= 1000) {
        s_scan = now;
        for (auto& [uuid, f] : g_mules) f.index = -1;
        for (int i = 0; i < n; ++i) {
            const char* r = arr + std::size_t(i) * kMuleSize;
            void* ent = Rd<std::int64_t>(r, 8) != -1 ? Rd<void*>(r, kMuleEntity) : nullptr;
            if (!ent) continue;
            const Who w = Identify(ent);
            void* dmg = ComponentLike(ent, "BanditDamageComponent");
            if (!w.has_uuid || w.uuid_raw == decltype(w.uuid_raw){} || !w.have_pos || !dmg || Dist(w.pos, me) > kFollowWithin)
                continue;
            auto [it, fresh] = g_mules.try_emplace(w.uuid_raw);
            if (fresh || it->second.entity != ent || it->second.id != Rd<std::uint64_t>(ent, kEntityId)) {
                it->second = Followed{};
                it->second.runner = mine;
            }
            it->second.gesture = ComponentLike(ent, "NpcGestureComponent");
            it->second.index = i, it->second.entity = ent, it->second.dmg = dmg, it->second.id = Rd<std::uint64_t>(ent, kEntityId);
        }
        for (const Mech& m : LoadedMechs()) {
            const Who w = Identify(m.entity);
            void* low = ComponentLike(m.entity, "LowComponent");
            if (!w.has_uuid || w.uuid_raw == decltype(w.uuid_raw){} || !w.have_pos || !low || Dist(w.pos, me) > kFollowWithin || !CanWalk(m, w.uuid_raw))
                continue;
            auto [it, fresh] = g_mules.try_emplace(w.uuid_raw);
            Followed& f = it->second;
            if (!fresh && f.index >= 0) continue;  // two with one name: the first
            const auto id = Rd<std::uint64_t>(m.entity, kEntityId);
            if (fresh || f.entity != m.entity || f.id != id) f = Followed{}, f.runner = mine, f.first = now;
            f.gesture = ComponentLike(m.entity, "NpcGestureComponent");
            f.index = 0, f.entity = m.entity, f.dmg = m.dmg, f.id = id, f.mech = low;
        }
        std::erase_if(g_mules, [](const auto& x) { return x.second.index < 0; });
    }
    for (int p = 0; p < 4; ++p) {
        net::Mules got;
        if (p == mine || !session::TakeMules(p, &got)) continue;
        for (const net::MulePos& m : got.list) {
            const auto it = g_mules.find(m.uuid);
            if (it == g_mules.end()) continue;
            Followed& f = it->second;
            f.tracks[p].Push(m.pos, m.heading, now);
            f.claims[p] = {m.dist, now};
        }
        CheckNames(p, got, me, now);
    }
    LARGE_INTEGER freq, tick;  // GetTickCount64 moves in steps of 15.6 ms, longer than a frame
    QueryPerformanceFrequency(&freq), QueryPerformanceCounter(&tick);
    const double frame_s = double(tick.QuadPart) / double(freq.QuadPart), dt = s_frame ? frame_s - s_frame : 0.0;
    s_frame = frame_s;
    const bool send = now - s_sent >= 100;
    std::vector<net::MulePos> out;
    static unsigned s_native = 0, s_stale = 0;
    static std::array<unsigned, 4> s_told{};
    static unsigned s_obeyed = 0;
    static double s_ordered = 0, s_walked = 0, s_pulled = 0, s_far = 0;
    std::vector<GivenOrder> orders;
    int following = 0;
    for (auto& [uuid, f] : g_mules) {
        const bool measured = f.measured;
        f.measured = false;
        const WalkOrder told = f.order;
        f.order = {};
        if (f.mech ? game::EntityFromId(f.id) != f.entity
                   : f.index >= n || Rd<void*>(arr + std::size_t(f.index) * kMuleSize, kMuleEntity) != f.entity)
            continue;
        if (Rd<std::uint64_t>(f.entity, kEntityId) != f.id || Rd<void*>(f.entity, 0x80))  // gone, or in a vehicle
            continue;
        Gauges g{};
        game::WorldTransform t{};
        if (Rd<std::uint8_t>(f.dmg, 0x59) || !ReadGauges(f.dmg, &g) || !game::GetWorldTransform(f.entity, &t))
            continue;  // in a scripted move
        if (f.mech && !MechWalks(f, g, now)) continue;
        if (const int down = f.mech ? 4 : DefeatType(g); down != 4) {  // left alone, the knock-outs are shared on their own
            g_fallen[uuid] = {{t.pos[0], t.pos[1], t.pos[2]}, now, down};
            continue;
        }
        if (const auto it = g_fallen.find(uuid); it != g_fallen.end()) {
            FellAt& at = it->second;
            const double moved = Dist(t.pos, at.pos);
            const Fallen is = FallenMule(moved, since_faint);
            if (is == Fallen::lies) {
                if (now - at.ms < 5000) std::copy_n(t.pos, 3, at.pos);  // still falling or sliding
                continue;
            }
            const FellAt fell = at;
            g_fallen.erase(it);
            const std::string id = HexBytes(uuid.data(), 16);
            if (is == Fallen::reset) {
                for (int k = 0; k < 3; ++k) t.pos[k] = fell.pos[k];
                const bool back = game::PlaceEntity(f.entity, t);
                net::EnemyDefeat d;
                d.uuid = uuid, d.flags = net::EnemyDefeat::kHasUuid, d.family = net::EnemyFamily::mule;
                d.type = static_cast<std::uint8_t>(fell.type), d.since_ms = GetTickCount64();
                g_applied.erase(id);
                LOG("[mule] %s was down and the game put it %.1f m away as you fainted: back %d, %s", id.c_str(), moved, back,
                    ApplyOutcome(-1, d, f.entity, f.dmg, 4, false).c_str());
                continue;
            }
            LOG("[mule] %s got up, %.0f s after its fall", id.c_str(), (now - fell.ms) / 1000.0);
        }
        const double d = Dist(t.pos, me);
        const int was = f.runner;
        const double claim = kDevTools && f.lure.Update(g_lured.contains(uuid), d, now) ? kLured : d;
        f.runner = MuleRunner(was, mine, claim, f.claims, now, now - f.since);
        if (f.runner != was) {
            f.since = now;
            LOG("[%s] %s is run by %s now: you are %.1f m from it", f.mech ? "mech" : "mule", HexBytes(uuid.data(), 16).c_str(),
                f.runner == mine ? "you" : PlayerText(f.runner).c_str(), d);
        }
        if (f.runner == mine) {
            if (!send || d > kRunWithin) continue;
            net::MulePos m;
            m.uuid = uuid, m.heading = static_cast<float>(Heading(t)), m.dist = static_cast<float>(claim);
            for (int k = 0; k < 3; ++k) m.pos[k] = static_cast<float>(t.pos[k]);
            out.push_back(m);
            continue;
        }
        ++following;
        const auto& track = f.tracks[f.runner];
        WalkTrack::Sample to;
        if (!track.Read(now, to)) { ++s_stale; continue; }
        const auto* goal = to.pos;
        const double drift = Dist(t.pos, goal);
        if (f.mech) {
            if (std::abs(goal[2] - t.pos[2]) > 3) continue;  // one of the two is down in the tar, or on another floor
            const double step = was == f.runner && measured ? Dist(goal, f.goal) : 0;
            std::copy_n(goal, 3, f.goal);
            if (const int is = f.check.Add(drift, step, dt)) {
                selfcheck::Auto("mech-follow", is > 0, "mech %s stands %.1f m from its place in player %d's world", HexBytes(uuid.data(), 16).c_str(),
                                drift, f.runner);
                if (is > 0) selfcheck::Ask("mech-follow", "Does the mech near you walk on its feet, without sliding or jumping?");
            }
        }
        if constexpr (kDevTools) {  // drawn by its runner's hologram: does this game's one go along?
            if (f.claims[f.runner].dist != kLured) f.drawn = 0;
            else if (!f.drawn) f.drawn = now;
            else if (now - f.drawn >= 3000 && f.drawn != 1) {
                f.drawn = 1;  // told once
                selfcheck::Auto("mule-lure", drift <= 3, "%s, drawn by player %d's hologram, stands %.1f m from its place in their game",
                                HexBytes(uuid.data(), 16).c_str(), f.runner, drift);
                if (drift <= 3 && d < 60)
                    selfcheck::Ask("mule-lure", "Did an enemy near you go to the hologram %s threw?", session::PlayerName(f.runner).c_str());
            }
        }
        const bool native = measured && was == f.runner && track.InStep(f.placed, t.pos, dt, drift);
        if (native) ++s_native;
        // Did the game move it as told since the last frame? Then the pull is only a net.
        const double mx = measured ? t.pos[0] - f.placed[0] : 0, my = measured ? t.pos[1] - f.placed[1] : 0;
        f.obeys.Add(measured ? told : WalkOrder{}, mx, my, t.pos, dt);
        const bool itself = f.obeys.Yes();
        if (told.step == Step::walk && measured) s_ordered += told.speed * dt, s_walked += std::hypot(mx, my);
        s_worst = std::max(s_worst, drift);
        if (!std::isfinite(drift) || Dist(goal, me) > kFollowWithin) continue;
        // Not while it plays a move of its own (a blow, a throw, a stagger).
        if (g_orders_on && !IsChoked(uuid) && !(f.gesture && Rd<void*>(f.gesture, kGestureNow)))
            f.order = NextStep(told.step == Step::walk, t.pos, Heading(t), to, track.vel);
        ++s_told[static_cast<int>(f.order.step)];
        if (itself) ++s_obeyed;
        s_far = std::max(s_far, d);
        if (f.order.step != Step::none) orders.push_back({f.entity, f.order, goal[2], to.heading});
        const double share = native ? 0.0 : itself ? NetShare(drift, dt) : FollowShare(drift, dt);
        // One told to walk or to turn turns itself: helped along slowly, not at all while it walks about the right way.
        double turn = FollowTurn(Heading(t), to.heading, itself ? 0.0 : share, itself ? dt * 0.25 : dt);
        if (itself && f.order.step == Step::walk && std::abs(TurnBy(Heading(t), to.heading)) < 0.5) turn = 0;
        if (share <= 0 && turn == 0) {
            std::copy_n(t.pos, 3, f.placed);
            f.measured = true;
            continue;
        }
        const double c = std::cos(turn), s = std::sin(turn);
        if (share > 0)
            for (int k = 0; k < 3; ++k) t.pos[k] += (goal[k] - t.pos[k]) * share;
        for (int col = 0; col < 3; ++col) {
            const float x = t.rot[col * 3], y = t.rot[col * 3 + 1];
            t.rot[col * 3] = static_cast<float>(c * x - s * y), t.rot[col * 3 + 1] = static_cast<float>(s * x + c * y);
        }
        if (!game::PlaceEntity(f.entity, t)) ++s_refused;
        else {
            std::copy_n(t.pos, 3, f.placed);
            f.measured = true;
            s_pulled += drift * share;
            if (share == 0) ++s_turns;
            else if (share >= 1) ++s_jumps;
            else ++s_moves;
        }
    }
    if (g_orders_on) GiveOrders(orders);
    if (send) {
        s_sent = now;
        std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.dist < b.dist; });
        if (out.size() > net::kMulesMax) out.resize(net::kMulesMax);
        if (!out.empty()) session::PublishMules(out);
    }
    if (now - s_log >= 10000) {
        if (s_native || s_stale) LOG("[mule] walking: %u native steps left alone, %u stale targets skipped", s_native, s_stale);
        s_native = s_stale = 0;
        const unsigned graph = g_by_graph.exchange(0), matching = g_by_matching.exchange(0), other = g_other_mover.exchange(0);
        void* const other_vtable = g_other_vtable.exchange(nullptr);
        if (s_told[1] || s_told[2] || s_told[3])
            LOG("[mule] own walk: told to walk %u, stand %u, turn %u, nothing %u frames; %u did it themselves; walks ordered %.1f m, "
                "walked %.1f m, pulled %.1f m; the game read %u commands (%u by motion matching, %u by the animation graph), "
                "%u of another mover (%s); up to %.0f m from you", s_told[1], s_told[2], s_told[3], s_told[0],
                s_obeyed, s_ordered, s_walked, s_pulled, matching + graph, matching, graph, other,
                other_vtable ? game::ClassName(&other_vtable) : other ? "no controller" : "none", s_far);
        s_told = {}, s_obeyed = 0, s_ordered = s_walked = s_pulled = s_far = 0;
        if (!g_mules.empty())
            LOG("[mule] %zu near: %d follow another player's world now; in 10 s %u small moves, %u jumps, %u refused, "
                "furthest off %.1f m, %u turns in place", g_mules.size(), following, s_moves, s_jumps, s_refused, s_worst, s_turns);
        s_log = now, s_moves = s_jumps = s_refused = s_turns = 0, s_worst = 0;
    }
}

// "the host (player 1), 2 guest(s) connected" / "guest 2 (player 3)" / "not in a session": which game's world a
// log is of. Enemies are per world: each PC logs its own, and logs the partners' reports against it ("[enemy] sync"),
// changing nothing.
std::string WhoAmI() {
    if (!session::Active()) return "not in a session";
    const session::Status st = session::GetStatus();
    char buf[96];
    if (st.role == CoopRole::host)
        std::snprintf(buf, sizeof(buf), "the host (player 1), %d guest(s) connected", st.partners);
    else if (st.my_player > 0)
        std::snprintf(buf, sizeof(buf), "guest %d (player %d), %d other player(s) connected", st.my_player,
                      st.my_player + 1, st.partners);
    else
        std::snprintf(buf, sizeof(buf), "a guest, not connected yet");
    return buf;
}

void TimeOfDay() {
    void* gm = Rd<void*>(game::Get().game_module_global, 0);
    void* tod = Rd<void*>(gm, 0x58);
    if (!tod) return;
    LOG("[enemy] time of day: hour %.2f, day %d (this world: %s)", Rd<float>(tod, 0x20), Rd<int>(tod, 0x28),
        WhoAmI().c_str());
}

}  // namespace

bool Install(bool on, bool outcomes) {
    const auto& a = game::Get();
    if (!on) {
        LOG("[enemy] enemy_log=0: enemies are not logged%s", outcomes ? " (enemy_sync needs enemy_log=1: off)" : "");
        return false;
    }
    g_outcomes = outcomes;
    g_camp_alert = outcomes && a.cp_force_alert;
    if (outcomes) LoadTemplate();
    if (outcomes) InstallOrders();
    LOG("[enemy] enemy_sync=%d: %s%s", outcomes ? 1 : 0,
        outcomes ? "a partner's MULE knock-out is applied to the same MULE here (a kill as a faint); a partner's camp "
                   "on Alert goes on Alert here when you are both within 150 m"
                 : "partners' knock-outs and camps are only logged here",
        outcomes && !a.cp_force_alert ? " (cp_force_alert not found: camp alerts only logged)" : "");
    if (a.gesture_start) hooks::Create("gesture_start", a.gesture_start, &GestureStartDetour, &g_gesture_start);
    if (a.gesture_stop) hooks::Create("gesture_stop", a.gesture_stop, &GestureStopDetour, &g_gesture_stop);
    if constexpr (kDevTools)
        if (a.skill_teleport) hooks::Create("skill_teleport", a.skill_teleport, &SkillTeleportDetour, &g_skill_teleport);
        if (a.bt_hit_prepare) hooks::Create("bt_hit_prepare", a.bt_hit_prepare, &HitPrepareDetour, &g_hit_prepare);
    if constexpr (kDevTools)
        if (a.bandit_choke) hooks::Create("bandit_choke", a.bandit_choke, &ChokeDetour, &g_choke);
    if (!a.npc_defeat || !a.bandit_manager || !a.ghostmech_manager) {
        LOG("[enemy] an address is missing: enemies are not logged");
        return false;
    }
    g_on = hooks::Create("npc_defeat", a.npc_defeat, &DefeatDetour, &g_defeat);
    return g_on;
}

void RequestBossProbe() { g_boss_probe_ask = true; }
void RequestProbe(bool cancel) { g_probe_request.store(cancel ? 2 : 1); }

void Tick(void* local_entity, unsigned long long now) {
    ProbeTick(local_entity, now);
    if (local_entity) LogAiParts();
    // The loaded MULEs into the F12 cast list too, every 5 s (test 18:24: none came through the component-build
    // hook; the pool is the sure source). castload::NoteNpc looks at each entity once.
    static unsigned long long s_cast_ms = 0;
    if (local_entity && now - s_cast_ms >= 5000 && !game::ReadGameState().loading) {
        s_cast_ms = now;
        std::vector<net::EnemyCandidate> c;
        std::vector<void*> ents;
        MuleCandidates(&c, &ents);
        for (std::size_t i = 0; i < ents.size(); ++i) {
            const double at[3] = {c[i].pos[0], c[i].pos[1], c[i].pos[2]};
            castload::NoteNpc(ents[i], at);
        }
    }
    if (!g_on) return;
    RefreshBts(now);
    const game::GameState gs = game::ReadGameState();
    if constexpr (kDevTools) {
        if (gs.lo & (1ull << 14 | 1ull << 15 | 1ull << 41 | 1ull << 42)) g_boss_memory.Died(now);  // GameOver, Faint, PlayerDied, PlayerFainted
        g_coop_boss = !gs.loading && session::PartnerConnected() && g_boss.bt.entity ? g_boss.bt.dmg : nullptr;
        g_shared_boss = g_coop_boss && session::MyPlayer() == 0 ? g_boss.bt.entity : nullptr;
    }
    game::WorldTransform t{};
    const bool have_me = local_entity && !gs.loading && game::GetWorldTransform(local_entity, &t);
    double me[3] = {};
    if (have_me)
        for (int i = 0; i < 3; ++i) me[i] = t.pos[i];
    DrainDefeats(me, have_me);  // always: the ring must not fill up
    for (int p = 0; p < 4; ++p) {
        KoFeed& kf = g_ko_feed[p];
        if (!kf.n || now < kf.last_ms || now - kf.last_ms < 150) continue;
        if (kf.n == 1) feed::Post("%s knocked out a MULE: down here too", session::DisplayName(p).c_str());
        else feed::Post("%s knocked out %u MULEs: down here too", session::DisplayName(p).c_str(), kf.n);
        kf.n = 0;
    }
    static ULONGLONG s_who_ms = 0;  // the header: whose world this log is of, at the start and on every change
    static std::string s_who;
    if (now - s_who_ms >= 1000) {
        s_who_ms = now;
        std::string who = WhoAmI();
        if (who != s_who) {
            LOG("[enemy] log of this game's own world: this game is %s (enemies are per world; the partners' reports "
                "are only compared with it: [enemy] sync)",
                who.c_str());
            s_who = std::move(who);
        }
    }
    if (!have_me) {
        EndFollow("a load");
        g_areas.Again();  // after a load you join the others' boss area again
        if (g_report_dirty) PublishReport();  // a defeat logged just before a load still goes out
        return;
    }
    g_cutscene_now = gs.cutscene;
    ReceiveReports(me, have_me, now);  // also in cutscenes (nothing is applied in one)
    RetryPending(GetTickCount64());
    static unsigned long long s_faint_ms = 0;
    if (gs.lo & (1ull << 41 | 1ull << 42)) s_faint_ms = now, g_areas.Again();  // PlayerDied, PlayerFainted
    const unsigned long long since_faint = s_faint_ms ? now - s_faint_ms : ~0ull;
    AreaTick(me, gs, now, since_faint);
    BossMovesTick(gs.cutscene, now);
    if constexpr (kDevTools) BossAttentionTick(local_entity, gs.cutscene, gs.lo, now);
    if (gs.cutscene) {
        if (g_report_dirty) PublishReport();
        return;
    }
    ApplyBtKills(GetTickCount64());  // not this frame's `now`: a kill noted since then would be from the future, and dropped
    DestroyWaitingMechs(GetTickCount64());
    BossTick(me, local_entity, gs.lo, now);
    if constexpr (kDevTools) NoticeHolograms(now), ChokeTick(me, now);
    if (!game::PrivateRoom(gs)) SyncMules(me, now, since_faint);
    if (now - g_camps_ms >= 500) {
        g_camps_ms = now;
        const bool summary = now - g_camp_summary_ms >= 60000;
        if (summary) g_camp_summary_ms = now;
        g_walk_camps.clear();
        WalkCamps("MULE", game::Get().bandit_manager, me, true, summary);
        WalkCamps("mech", game::Get().ghostmech_manager, me, true, summary);
        std::sort(g_walk_camps.begin(), g_walk_camps.end(),
                  [](const net::EnemyCamp& a, const net::EnemyCamp& b) { return a.dist_dm < b.dist_dm; });
        if (g_walk_camps.size() > net::kEnemyCampsMax) g_walk_camps.resize(net::kEnemyCampsMax);
        g_my_camps = g_walk_camps;
        PublishReport();
    } else if (g_report_dirty) {
        PublishReport();
    }
    if (now - g_census_ms >= 2000) {
        g_census_ms = now;
        Census(me);
        MechCensus(me);
        BtCensus(me, now);
    }
    LogChase(me, now);
    if (now - g_tod_ms >= 60000) {
        g_tod_ms = now;
        TimeOfDay();
    }
}

int MuleState(const std::array<std::uint8_t, 16>& uuid) {
    std::vector<net::EnemyCandidate> here;
    std::vector<void*> ents;
    MuleCandidates(&here, &ents);
    for (std::size_t i = 0; i < here.size(); ++i) {
        Gauges g{};
        if (here[i].has_uuid && here[i].uuid == uuid) {
            void* dmg = ComponentLike(ents[i], "DamageComponent");
            return dmg && ReadGauges(dmg, &g) ? DefeatType(g) : -1;
        }
    }
    return -1;
}

float BtLife(void* entity) {
    Gauges g{};
    void* dmg = ComponentLike(entity, "BTDamageComponent");
    if (!dmg || !ReadGauges(dmg, &g) || !(g.flags[0] & 1) || g.max[0] <= 0) return -1;
    return std::max(g.cur[0], 0.f) / g.max[0];
}

bool GiveBtDeadlyHit(void* entity) {
    Gauges g{};
    void* dmg = ComponentLike(entity, "BTDamageComponent");
    if (!g_outcomes || !dmg || g_queued.size() >= 256 || !ReadGauges(dmg, &g) || !(g.flags[0] & 1) || g.cur[0] <= 0) return false;
    if (!DestroyByHit(dmg, g.max[0])) return false;
    net::EnemyDefeat d;
    d.since_ms = GetTickCount64();
    g_queued[dmg] = {d.since_ms, -1, d};
    return true;
}

bool SharedBoss(const void* entity) {
    const void* boss = g_shared_boss.load(std::memory_order_relaxed);
    return boss && (!entity || entity == boss);
}

void SenseBTs(const game::WorldTransform& me, perks::Sense& out, std::vector<std::uint64_t>& ids) {
    out = {};
    ids.clear();
    RefreshBts(GetTickCount64());
    std::uint64_t aimed = 0;  // the one your Odradek points at counts even when it is missing from the list
    double at[3];
    bool missing = game::OdradekBt(&aimed, at);
    for (const Bt& b : g_bts) {
        if (!BtAlive(b)) continue;
        const auto id = Rd<std::uint64_t>(b.entity, kEntityId);
        const auto kind = id >> 56;
        if (kind != 5 && kind != 6) continue;
        if (id == aimed) missing = false;
        // A dead one stays in the game's list, back at its first place and without a life to read; so do all when the fight is over.
        if (BtLife(b.entity) <= 0) continue;
        game::WorldTransform t{};
        if (!game::GetWorldTransform(b.entity, &t)) continue;
        if (out.Include({me.pos[0], me.pos[1], me.pos[2]}, {t.pos[0], t.pos[1], t.pos[2]}, me.rot[3], me.rot[4])) ids.push_back(id);
    }
    if (missing) {
        if (out.Include({me.pos[0], me.pos[1], me.pos[2]}, {at[0], at[1], at[2]}, me.rot[3], me.rot[4])) ids.push_back(aimed);
        static std::uint64_t s_logged = 0;
        if (s_logged != aimed) s_logged = aimed, LOG("[bt] your Odradek points at BT %016llX, which is not in our list (%zu noted)", aimed, g_bts.size());
    }
    const unsigned long long now = GetTickCount64();
    std::erase_if(g_bt_fell, [&](const auto& x) {
        const auto& [id, ms] = x;
        if (now - ms < 3000) return false;
        if (now - ms < 10000)  // older: nobody sensed then
            selfcheck::Auto("bt-radar", std::find(ids.begin(), ids.end(), id) == ids.end(), "BT %016llX died %.0f s ago; the radar shows %d of the %zu in the game's list",
                            id, (now - ms) / 1000.0, out.count, g_bts.size());
        return true;
    });
}

void NotePartnerPos(int player, const double pos[3]) {
    if (player < 0 || player > 3) return;
    for (int i = 0; i < 3; ++i) g_partner_pos[player].pos[i] = pos[i];
    g_partner_pos[player].at = GetTickCount64();
}

}  // namespace ds2coop::enemies
