#include "mod/backpack.hpp"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "mod/backpack_rules.hpp"
#include "mod/bodies_logic.hpp"
#include "mod/game.hpp"
#include "mod/log.hpp"

namespace ds2coop::game {

namespace {

// DSBackpackComponent: +0x48 the backpack entity (its lock, a CRITICAL_SECTION, at +0x2A8), +0x360 the applied look
// ("vis"), +0x2638 the wanted one. A look block: 30 cells of 0x120 (+0 type, +4 id, +8 / +0xC position, +0x10 helper
// pointer, +0x18 enabled, +0x1A rotation, +0x1C flags, +0x20..+0x11F stats), then +0x21C0 / +0x21C1 accessories,
// +0x21C4 colour, +0x21C8 rain cover on (u8; +0x21C9..B padding nobody sets), +0x21CC its level (u32), +0x21D0 its durability, +0x21D4.. gauges.
constexpr std::size_t kVis = 0x360, kBlock = 0x22D8, kCell = 0x120, kCells = 30;
constexpr std::size_t kDetached = 0x211;  // of the component, u8: the game's own mark while it is taken off
constexpr std::size_t kAcc = 0x21C0, kColour = 0x21C4, kRainOn = 0x21C8, kRainLevel = 0x21CC, kRainDur = 0x21D0;

template <class T>
T Read(const void* base, std::size_t off) {
    T v{};
    if (base) ReadMemory(static_cast<const char*>(base) + off, &v, sizeof(v));
    return v;
}
template <class T>
void Put(void* base, std::size_t off, T v) {
    std::memcpy(static_cast<char*>(base) + off, &v, sizeof(v));
}

// The player's DSBackpackComponent and its entity, or null.
char* Component(void* player, void** entity) {
    void* eqm = FindComponent(player, "DSPlayerEquipmentManageComponent");
    char* link = Read<char*>(eqm, 0xB50);  // a weak link to the component's +0x20
    char* comp = link ? link - 0x20 : nullptr;
    if (!comp || !IsClass(comp, "DSBackpackComponent")) return nullptr;
    *entity = Read<void*>(comp, 0x48);
    return *entity ? comp : nullptr;
}

bool CopyBlock(void* entity, const char* vis, void* out) {
    auto* lock = reinterpret_cast<CRITICAL_SECTION*>(static_cast<char*>(entity) + 0x2A8);
    EnterCriticalSection(lock);
    const bool ok = ReadMemory(vis, out, kBlock);
    LeaveCriticalSection(lock);
    return ok;
}

using BlockFn = void*(__fastcall*)(void*);
using CopyFn = void(__fastcall*)(void*, const void*);
using ApplyFn = void(__fastcall*)(void*, float, std::uint8_t);
using ParamFn = void*(__fastcall*)(void*, std::uint8_t);

bool HaveApply() {
    const Addresses& a = Get();
    return a.backpack_init_look && a.backpack_copy_look && a.backpack_set_wanted && a.backpack_apply &&
           a.backpack_option_param && a.backpack_option_resource;
}

// Whether the game has the option of this type loaded (the rebuild does not check, and crashes without it).
bool OptionLoaded(std::uint8_t type) {
    __try {
        void* param = reinterpret_cast<ParamFn>(Get().backpack_option_param)(nullptr, type);
        return param && reinterpret_cast<BlockFn>(Get().backpack_option_resource)(param);
    } __except (EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}

bool CallDefaults(void* blk, const void* vis) {
    __try {
        reinterpret_cast<BlockFn>(Get().backpack_init_look)(blk);
        reinterpret_cast<CopyFn>(Get().backpack_copy_look)(blk, vis);
        return true;
    } __except (EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}

bool CallApply(void* vis, const void* blk) {
    __try {
        reinterpret_cast<CopyFn>(Get().backpack_set_wanted)(vis, blk);
        reinterpret_cast<ApplyFn>(Get().backpack_apply)(vis, 0.0f, 0);
        return true;
    } __except (EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}

// The first field we set that differs between two blocks (for the log), or null if none.
const char* Difference(const char* a, const char* b) {
    static char what[64];
    for (std::size_t i = 0; i < kCells; ++i) {
        const char* x = a + i * kCell;
        const char* y = b + i * kCell;
        const char* field = std::memcmp(x, y, 4)          ? "type"
                            : std::memcmp(x + 4, y + 4, 4) ? "id"
                            : x[0x18] != y[0x18]           ? "enabled"
                            : std::memcmp(x + 0x1A, y + 0x1A, 2) ? "rotation"
                            : std::memcmp(x + 0x1C, y + 0x1C, 2) ? "flags"
                                                                  : nullptr;
        if (field) {
            std::snprintf(what, sizeof(what), "cell %zu %s", i, field);
            return what;
        }
    }
    if (std::memcmp(a + kAcc, b + kAcc, 2)) return "accessories";
    if (std::memcmp(a + kColour, b + kColour, 4)) return "colour";
    if (a[kRainOn] != b[kRainOn]) return "rain cover on";
    if (std::memcmp(a + kRainLevel, b + kRainLevel, 4)) return "rain cover level";
    if (std::memcmp(a + kRainDur, b + kRainDur, 4)) return "rain cover durability";
    return nullptr;
}

// Per body slot (game::CurrentBodySlot): with one shared record two bodies would reset each other every frame.
struct Applied {
    unsigned long long checked_ms = 0, wear_ms = 0;
    void* body = nullptr;
    int misses = 0;
};
Applied g_applied[bodies::kSlots];
Applied& St() { return g_applied[CurrentBodySlot()]; }
int g_logs = 0, g_skip_logs = 0, g_wear_logs = 0;
bool g_shelter_logged = false;

using LifeFn = void(__fastcall*)(void*, float);

bool CallSetLife(void* comp, float life) {
    __try {
        reinterpret_cast<LifeFn>(Get().backpack_set_life)(comp, life);
        return true;
    } __except (EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}

// The body's backpack wears like the partner's (its rust: DSBackpackComponent +0x8C life, +0x90 = 1 - life / its
// resource's InitialLife +0x114, shown as the CorrosionRate shader value; docs, "The backpack"). The game shelters only
// the local player's backpack node from timefall (node +0xBE / +0xBF, set with the rain cover), so the body's would
// rust on its own: its node is marked sheltered, and its life set to the partner's with the game's setter 0xF35580.
void KeepWear(char* comp, void* entity, std::uint16_t wear) {
    char* node = Read<char*>(Read<void*>(comp, 0x68), 0x50);  // its carrier's root node
    void* mgr = nullptr;
    if (Get().baggage_manager) ReadMemory(Get().baggage_manager, &mgr, 8);
    // Only the body's own node (its id has the partner bit), never one the manager takes for the local player's.
    if (node && mgr && (Read<std::uint32_t>(node, 0x20) & 0x80000000u) && node != Read<void*>(mgr, 0x24290) &&
        node != Read<void*>(mgr, 0x24288)) {
        node[0xBE] = 1;
        node[0xBF] = 0;
    } else if (!g_shelter_logged) {
        g_shelter_logged = true;
        LOG("[backpack] the body's backpack node %p is not one of its own: not sheltered from timefall", node);
    }
    void* res = Read<void*>(comp, 0x30);
    const float max = Read<float>(res, 0x114);
    // The setter reads both belt entities without a check.
    if (!Get().backpack_set_life || !res || !std::isfinite(max) || !(max > 0) || !Read<void*>(comp, 0x2F0) ||
        !Read<void*>(comp, 0x310))
        return;
    const float want = wear / 65535.0f;
    const float now_wear = Read<float>(comp, 0x90);
    if (std::isfinite(now_wear) && std::fabs(now_wear - want) <= 0.002f) return;
    const float life = std::clamp((1.0f - want) * max, 0.0f, max);
    auto* lock = reinterpret_cast<CRITICAL_SECTION*>(static_cast<char*>(entity) + 0x2A8);
    EnterCriticalSection(lock);
    const bool ok = CallSetLife(comp, life);
    LeaveCriticalSection(lock);
    if (g_wear_logs < 20) {
        ++g_wear_logs;
        LOG("[backpack] the body's backpack wear %.3f -> %.3f (life %.1f of %.1f): %s", now_wear, want, life, max,
            ok ? "set" : "FAILED");
    }
}

}  // namespace

const void* DetachedBackpackNode(void* player) {
    void* entity = nullptr;
    const char* comp = Component(player, &entity);
    if (!comp || !backpack::StandsAlone(Read<std::uint8_t>(comp, kDetached) != 0, Read<void*>(entity, 0x80))) return nullptr;
    const void* node = Read<void*>(Read<void*>(comp, 0x68), 0x50);
    return node && !Read<void*>(node, 0x40) ? node : nullptr;  // +0x40: the node it hangs under
}

bool ReadBackpack(void* player, net::Backpack* out) {
    void* entity = nullptr;
    const char* comp = Component(player, &entity);
    if (!comp) return false;
    alignas(32) static char blk[kBlock];  // game thread only
    if (!CopyBlock(entity, comp + kVis, blk)) return false;
    out->cells.clear();
    for (std::size_t i = 0; i < kCells; ++i) {
        const char* c = blk + i * kCell;
        net::BackpackCell cell;
        cell.index = static_cast<std::uint8_t>(i);
        cell.type = static_cast<std::uint8_t>(c[0]);
        std::memcpy(&cell.id, c + 4, 4);
        cell.enabled = c[0x18] ? 1 : 0;
        std::memcpy(&cell.rotation, c + 0x1A, 2);
        std::memcpy(&cell.flags, c + 0x1C, 2);
        if (cell.id == 0 || cell.type < 1 || cell.type > 94) continue;
        // An item covers several cells, all with its id: the one that is on draws it, and it is not always the first (#65).
        const auto same = std::find_if(out->cells.begin(), out->cells.end(), [&](const net::BackpackCell& o) { return o.id == cell.id; });
        if (same == out->cells.end()) out->cells.push_back(cell);
        else if (cell.enabled && !same->enabled) *same = cell;
    }
    out->accessory[0] = static_cast<std::uint8_t>(blk[kAcc]) <= 8 ? static_cast<std::uint8_t>(blk[kAcc]) : 0;
    out->accessory[1] = static_cast<std::uint8_t>(blk[kAcc + 1]) <= 8 ? static_cast<std::uint8_t>(blk[kAcc + 1]) : 0;
    std::memcpy(&out->colour, blk + kColour, 4);
    out->rain_on = Read<std::uint8_t>(blk, kRainOn) ? 1 : 0;
    const auto level = Read<std::uint32_t>(blk, kRainLevel);
    out->rain_level = static_cast<std::uint8_t>(level <= 2 ? level : 0);
    std::memcpy(&out->rain_durability, blk + kRainDur, 4);
    const float wear = Read<float>(comp, 0x90);
    out->wear = static_cast<std::uint16_t>(std::isfinite(wear) ? std::lround(std::clamp(wear, 0.0f, 1.0f) * 65535) : 0);
    out->place = {};
    WorldTransform at{};
    if (backpack::StandsAlone(Read<std::uint8_t>(comp, kDetached) != 0, Read<void*>(entity, 0x80)) && GetWorldTransform(entity, &at)) {
        out->place.off = true;
        std::memcpy(out->place.pos, at.pos, sizeof(at.pos));
        std::memcpy(out->place.rot, at.rot, sizeof(at.rot));
    }
    return true;
}

namespace {

// The option slots (docs/re/backpack-attachments.md): vis+0x45B0 + i * 0x60: +0 the applied cell, +0x48 the option's
// entity (+0x78 / +0x98 flags, +0x366 / +0x367 shown), +0x58 a flags byte; vis+0x56EB asleep, +0x56EC rebuild all,
// +0x56F4 hidden by the variant, comp+0x2A4 the variant. Logged for yours and the body's when it changes (every 2 s).
void LogOptions(const char* who, char* comp, std::string* last) {
    const char* vis = comp + kVis;
    char line[2048];
    int n = std::snprintf(line, sizeof(line), "asleep %u, rebuild-all %u, variant-hidden %u, variant %u;",
                          Read<std::uint8_t>(vis, 0x56EB), Read<std::uint8_t>(vis, 0x56EC),
                          Read<std::uint8_t>(vis, 0x56F4), Read<std::uint32_t>(comp, 0x2A4));
    for (std::size_t i = 0; i < kCells && n > 0 && n < static_cast<int>(sizeof(line)) - 120; ++i) {
        const char* slot = vis + 0x45B0 + i * 0x60;
        const char* cell = vis + i * kCell;
        const auto id = Read<std::uint32_t>(cell, 4);
        const char* e = Read<const char*>(slot, 0x48);
        if (!id && !e) continue;
        n += std::snprintf(line + n, sizeof(line) - n, " [%zu type %u at %u,%u%s: %s", i, Read<std::uint8_t>(cell, 0),
                           Read<std::uint32_t>(cell, 8), Read<std::uint32_t>(cell, 0xC),
                           Read<std::uint8_t>(cell, 0x18) ? "" : " off", e ? "entity" : "NO ENTITY");
        if (e)
            n += std::snprintf(line + n, sizeof(line) - n, " +78 %X +98 %X shown %u/%u", Read<std::uint32_t>(e, 0x78),
                               Read<std::uint32_t>(e, 0x98), Read<std::uint8_t>(e, 0x366), Read<std::uint8_t>(e, 0x367));
        n += std::snprintf(line + n, sizeof(line) - n, "]");
    }
    if (*last == line) return;
    *last = line;
    LOG("[backpack] %s options: %s", who, line);
}

std::string g_options_yours, g_options_body[bodies::kSlots];
unsigned long long g_options_ms[bodies::kSlots] = {};

}  // namespace

void ApplyBackpack(void* body, const net::Backpack& look, unsigned long long now) {
    if (!body || !HaveApply()) return;
    if (body != St().body) St() = Applied{}, St().body = body;
    void* entity = nullptr;
    char* comp = Component(body, &entity);
    char* vis = comp ? comp + kVis : nullptr;
    // Its init ran (the rebuild returns at once without +0x50F0, and reads +0x5240 unchecked).
    if (!vis || !Read<void*>(vis, 0x50F0) || !Read<void*>(vis, 0x5240)) return;
    if (now - g_options_ms[CurrentBodySlot()] >= 2000) {  // the attachment check (reads only)
        g_options_ms[CurrentBodySlot()] = now;
        LogOptions("the body's", comp, &g_options_body[CurrentBodySlot()]);
        void* yours_entity = nullptr;
        if (char* yours = Component(LocalPlayerEntity(), &yours_entity)) LogOptions("your", yours, &g_options_yours);
    }
    if (!St().wear_ms || now - St().wear_ms >= 250) {  // the wear, on its own clock: it creeps under timefall
        St().wear_ms = now;
        KeepWear(comp, entity, look.wear);
    }
    // The look: checked every 500 ms; after a re-apply that did not take, less often (up to every 10 s).
    const unsigned long long wait = std::min(500ull << std::min(St().misses, 5), 10000ull);
    if (St().checked_ms && now - St().checked_ms < wait) return;
    St().checked_ms = now;
    alignas(32) static char blk[kBlock], now_blk[kBlock];  // game thread only
    if (!CopyBlock(entity, vis, now_blk) || !CallDefaults(blk, now_blk)) return;  // keeps its positions and gauges
    int dropped = 0;
    for (std::size_t i = 0; i < kCells; ++i) {  // every cell empty, then the received ones
        char* c = blk + i * kCell;
        c[0] = 0;
        Put<std::uint32_t>(c, 4, 0);
        c[0x18] = 0;
        Put<std::uint16_t>(c, 0x1A, 0);
        Put<std::uint16_t>(c, 0x1C, 0);
        std::memset(c + 0x20, 0, kCell - 0x20);
    }
    for (const net::BackpackCell& cell : look.cells) {
        if (cell.index >= kCells) continue;
        if (cell.enabled && !OptionLoaded(cell.type)) {
            ++dropped;
            continue;
        }
        char* c = blk + cell.index * kCell;
        c[0] = static_cast<char>(cell.type);
        Put<std::uint32_t>(c, 4, cell.id);
        c[0x18] = static_cast<char>(cell.enabled);
        Put<std::uint16_t>(c, 0x1A, cell.rotation);
        Put<std::uint16_t>(c, 0x1C, cell.flags);
    }
    blk[kAcc] = static_cast<char>(look.accessory[0]);
    blk[kAcc + 1] = static_cast<char>(look.accessory[1]);
    Put<float>(blk, kColour, look.colour);
    blk[kRainOn] = static_cast<char>(look.rain_on ? 1 : 0);  // one byte: +0x21C9.. are padding the game never sets
    Put<std::uint32_t>(blk, kRainLevel, look.rain_level);
    Put<float>(blk, kRainDur, look.rain_durability);
    const char* before = Difference(blk, now_blk);
    if (!before) {
        St().misses = 0;
        return;
    }
    bool ok;
    {
        auto* lock = reinterpret_cast<CRITICAL_SECTION*>(static_cast<char*>(entity) + 0x2A8);
        EnterCriticalSection(lock);
        {
            const PartnerScope scope;  // the option entities it makes are the body's
            PlayerSlots slots;
            SavePlayerSlots(&slots);
            ok = CallApply(vis, blk);
            RestorePlayerSlots(slots, "when its backpack changed");
        }
        LeaveCriticalSection(lock);
    }
    if (dropped && g_skip_logs < 10) {
        ++g_skip_logs;
        LOG("[backpack] %d option(s) not loaded in this game: left off the body's backpack", dropped);
    }
    CopyBlock(entity, vis, now_blk);
    const char* after = ok ? Difference(blk, now_blk) : nullptr;
    St().misses = after ? St().misses + 1 : 0;
    if (g_logs < 30) {
        ++g_logs;
        LOG("[backpack] the body's backpack (%s differed): %zu cell(s), accessories %u/%u, colour %.0f, rain cover %u "
            "(level %u): %s%s%s", before, look.cells.size(), look.accessory[0], look.accessory[1], look.colour,
            look.rain_on, look.rain_level, ok ? "applied" : "FAILED", after ? "; the game still shows another " : "",
            after ? after : "");
    }
}

namespace {

// Per body slot: the backpack entity we put down (null: none).
struct Down {
    void* entity = nullptr;
    unsigned long long check_ms = 0;  // when to say where it really stands, 0: said
    unsigned long long next_ms = 0;   // no other change of its mover before this
    int moves = 0;
    backpack::Glide glide;
};
Down g_down[bodies::kSlots];
int g_place_logs = 0;

bool CallMover(void* fn, void* comp) {
    __try {
        reinterpret_cast<BlockFn>(fn)(comp);
        return true;
    } __except (EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}

}  // namespace

void PlaceBackpack(void* body, const net::BackpackPlace& at, bool down, unsigned long long now) {
    Down& d = g_down[CurrentBodySlot()];
    if (!body || (!down && !d.entity) || !Get().backpack_fixed_mover || !Get().backpack_attach_mover) return;
    void* entity = nullptr;
    char* comp = Component(body, &entity);
    if (!comp || Read<void*>(entity, 0x80) != body) return;  // only one that is the body's own child
    void* const res = Read<void*>(comp, 0x30);  // both movers' resources, and what the switch back writes to unchecked
    if (!Read<void*>(res, 0x80) || !Read<void*>(res, 0xA0) || !Read<void*>(comp, 0x1D8)) return;
    if (d.entity && d.entity != entity) d = {};              // the game made it another one, on its back
    constexpr std::size_t kMover = 0xC0, kTarget = 0x60;     // the fixed mover puts its entity at +0x60 in each update
    const auto fixed = [&] {
        void* mover = Read<void*>(entity, kMover);
        return mover && std::strcmp(ClassName(mover), ".?AVFixedPositionMover@@") == 0 ? static_cast<char*>(mover) : nullptr;
    };
    WorldTransform want{}, is{};
    if (down) {
        const net::BackpackPlace& shown = d.glide.At(at, now);
        std::memcpy(want.pos, shown.pos, sizeof(want.pos));
        std::memcpy(want.rot, shown.rot, sizeof(want.rot));
    }
    if (!GetWorldTransform(entity, &is)) return;
    const auto off_by = [&] { return std::hypot(is.pos[0] - want.pos[0], is.pos[1] - want.pos[1], is.pos[2] - want.pos[2]); };
    char* mover = fixed();
    WorldTransform target{};
    if (mover) target = Read<WorldTransform>(mover, kTarget);
    const bool there = mover && std::memcmp(&target, &want, 60) == 0 && off_by() < 0.01;
    const backpack::Step step = backpack::Next(down, mover != nullptr, d.entity == entity, there);
    if (d.check_ms && now >= d.check_ms && down) {
        d.check_ms = 0;
        if (g_place_logs < 60) {
            ++g_place_logs;
            WorldTransform b{};
            GetWorldTransform(body, &b);
            LOG("[backpack] body %d: its backpack stands at %.2f %.2f %.2f, %.2f m from where its player's is, %.2f m from the body (visible %d, "
                "placed %d time(s))", CurrentBodySlot(), is.pos[0], is.pos[1], is.pos[2], off_by(),
                std::hypot(is.pos[0] - b.pos[0], is.pos[1] - b.pos[1], is.pos[2] - b.pos[2]), EntityVisible(entity), d.moves);
        }
    }
    if (step == backpack::Step::none || (step != backpack::Step::move && now < d.next_ms)) return;
    bool ok = true;
    {
        const PartnerScope scope;
        PlayerSlots slots;
        SavePlayerSlots(&slots);
        auto* lock = reinterpret_cast<CRITICAL_SECTION*>(static_cast<char*>(entity) + 0x2A8);
        EnterCriticalSection(lock);
        if (step == backpack::Step::put_back) {
            ok = CallMover(Get().backpack_attach_mover, comp);
        } else {
            if (!mover) ok = CallMover(Get().backpack_fixed_mover, comp), mover = fixed();
            ok = ok && mover;
            if (ok) std::memcpy(mover + kTarget, &want, sizeof(want));
        }
        LeaveCriticalSection(lock);
        if (ok && step != backpack::Step::put_back) ok = PlaceEntity(entity, want), ++d.moves;
        RestorePlayerSlots(slots, "when its backpack was put down or back");
    }
    if (step == backpack::Step::move && ok) return;
    d.next_ms = now + 500;
    if (step == backpack::Step::put_back && ok) d = {}, d.next_ms = now + 500;
    else if (step == backpack::Step::put_down && mover) d.entity = entity, d.moves = 1, d.check_ms = now + 1000;
    if (g_place_logs >= 60) return;
    ++g_place_logs;
    void* m = Read<void*>(entity, kMover);
    if (step == backpack::Step::put_back)
        LOG("[backpack] body %d: its backpack is on its back again (mover %s): %s", CurrentBodySlot(), m ? ClassName(m) : "-", ok ? "ok" : "FAILED");
    else
        LOG("[backpack] body %d: its backpack put down at %.2f %.2f %.2f (mover %s): %s", CurrentBodySlot(), want.pos[0], want.pos[1],
            want.pos[2], m ? ClassName(m) : "-", ok ? "ok" : "FAILED");
}

void SetBackpackLight(void* body, const float colour[4]) {
    void* entity = nullptr;
    char* comp = Component(body, &entity);
    if (!comp) return;
    const float c[4] = {colour[0], colour[1], colour[2], colour[2]};
    const float intensity = colour[3];
    auto* lock = reinterpret_cast<CRITICAL_SECTION*>(static_cast<char*>(entity) + 0x2A8);
    EnterCriticalSection(lock);
    std::memcpy(comp + 0x57D0, c, sizeof(c));
    std::memcpy(comp + 0x57E0, &intensity, sizeof(float));
    std::memcpy(comp + 0x5600, c, sizeof(c));
    std::memcpy(comp + 0x5610, &intensity, sizeof(float));
    LeaveCriticalSection(lock);
}

void ForgetBackpack() { St() = Applied{}, g_down[CurrentBodySlot()] = {}; }

void LogBackpackPlace(void* player, unsigned long long now) {
    static unsigned long long s_ms = 0;
    static int s_logs = 0;
    static void* s_parent = nullptr;
    static void* s_mover_vt = nullptr;
    static double s_pos[3] = {};
    static bool s_known = false;
    if (!player || now - s_ms < 250 || s_logs >= 300) return;
    s_ms = now;
    void* entity = nullptr;
    if (!Component(player, &entity)) return;
    void* parent = Read<void*>(entity, 0x80);
    void* mover = Read<void*>(entity, 0xC0);
    void* mover_vt = Read<void*>(mover, 0);
    WorldTransform t{};
    if (!GetWorldTransform(entity, &t)) return;
    const bool on = parent == player;
    const double moved = std::hypot(t.pos[0] - s_pos[0], t.pos[1] - s_pos[1], t.pos[2] - s_pos[2]);
    if (s_known && parent == s_parent && mover_vt == s_mover_vt && (on || moved < 0.5)) return;
    s_known = true, s_parent = parent, s_mover_vt = mover_vt;
    std::memcpy(s_pos, t.pos, sizeof(s_pos));
    WorldTransform me{};
    const bool have_me = GetWorldTransform(player, &me);
    ++s_logs;
    if (on)
        LOG("[backpack] yours: on your back (mover %s)", mover ? ClassName(mover) : "-");
    else
        LOG("[backpack] yours: off: at %.2f %.2f %.2f, %.2f m from you, parent %s (mover %s)", t.pos[0], t.pos[1], t.pos[2],
            have_me ? std::hypot(t.pos[0] - me.pos[0], t.pos[1] - me.pos[1], t.pos[2] - me.pos[2]) : -1.0,
            parent ? ClassName(parent) : "none", mover ? ClassName(mover) : "-");
}

}  // namespace ds2coop::game
