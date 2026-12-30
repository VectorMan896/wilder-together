#include "mod/outfit.hpp"
#include "mod/backpack.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <string>
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>

#include "mod/bodies_logic.hpp"
#include "mod/game.hpp"
#include "mod/log.hpp"
#include "mod/mute.hpp"

namespace ds2coop::game {

namespace {

template <class T>
T Read(const void* base, std::size_t off) {
    T v{};
    if (base) ReadMemory(static_cast<const char*>(base) + off, &v, sizeof(v));
    return v;
}

constexpr std::uint32_t kBodyVariantTag = 0x397D961C;  // the suit resource's element holding the art parts (0xE56913)

using McFn = void(__fastcall*)(void* model_control);
using SetArtPartsFn = void(__fastcall*)(void* entity, void* art_parts);
using SetVariantFn = void(__fastcall*)(void* model_control, std::uint8_t variant);

bool CallDress(void* mc, void* body, void* arts, std::uint8_t variant, void* element) {
    __try {
        reinterpret_cast<McFn>(Get().model_control_clear)(mc);
        reinterpret_cast<SetArtPartsFn>(Get().entity_set_art_parts)(body, arts);
        reinterpret_cast<SetVariantFn>(Get().model_control_variant)(mc, variant);
        *reinterpret_cast<void**>(static_cast<char*>(mc) + 0x2E18) = static_cast<char*>(element) + 0x38;
        *reinterpret_cast<std::uint8_t*>(static_cast<char*>(mc) + 0x2CED) = 1;  // apply every part on the next PostUpdate
        return true;
    } __except (EXCEPTION_CONTINUE_SEARCH) {  // inside the engine: let the game crash and dump
        return false;
    }
}

// The DSPlayerBootsComponent of the player's worn-shoes child (children: +0x88 first, +0x90 next sibling).
void* FindBoots(void* player) {
    void* child = Read<void*>(player, 0x88);
    for (int i = 0; child && i < 128; ++i, child = Read<void*>(child, 0x90)) {
        if (void* boots = FindComponent(child, "DSPlayerBootsComponent")) return boots;
    }
    return nullptr;
}

constexpr std::size_t kBootsTarget = 0x70, kBootsTargetSize = 0x20;
constexpr std::uint8_t kNoBoots = 0x48;  // boots type "none"; assumed the highest (not checked: a guard, logged)
// ModelControl hide masks (+0x5A8 + 8 * slot), slots 7..10: bit 0 is the equipment manager's reason (0xF64153).
constexpr std::size_t kShoeSlotMasks[] = {0x5E0, 0x5E8, 0x5F0, 0x5F8};

// Copies the target block so the boots update never sees a half-written one: +0x73.. first, then the suit variant
// +0x70, the right type +0x72 and the left type +0x71 last (the update compares those bytes to decide what to redo).
bool CopyBootsTarget(char* to, const char* from) {
    __try {
        volatile char* const v = to;  // volatile: the compiler keeps the order
        for (std::size_t i = 3; i < kBootsTargetSize; ++i) v[i] = from[i];
        v[0] = from[0];
        v[2] = from[2];
        v[1] = from[1];
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {  // our own stores: skip them rather than crash
        return false;
    }
}

// ---- the suit: streaming ----

constexpr std::uint8_t kNoSuit = 9;

// Per body slot (game::CurrentBodySlot, set by puppet.cpp around each body's work): the suit load in progress, the
// exoskeleton tried, the shadow and parts checks. Shared, two bodies would cancel each other's suit load every frame.
struct BodyLook {
    std::uint8_t pending = kNoSuit;  // the suit the body's component is loading (its +0x80)
    unsigned long long pending_ms = 0;
    std::uint8_t failed = kNoSuit;   // a suit that could not be loaded, and when it may be tried again
    unsigned long long retry_ms = 0;
    int suit_logs = 0;     // "cannot be loaded"
    int costume_logs = 0;  // costume changes
    int boots_logs = 0;    // a change logged every frame would mean something keeps undoing it
    std::uint8_t exo_tried = 0;
    unsigned long long exo_tried_ms = 0;
    int exo_logs = 0;
    unsigned long long shadow_ms = 0;
    int shadow_clears = 0;
    std::string shadow_logged;
    std::string parts_logged;
    unsigned long long parts_ms = 0;
};
BodyLook g_looks[bodies::kSlots];
BodyLook& St() { return g_looks[CurrentBodySlot()]; }

void* StreamingManager() {
    void* mgr = nullptr;
    if (Get().streaming_manager_global) ReadMemory(Get().streaming_manager_global, &mgr, sizeof(mgr));
    return mgr;
}

bool HaveStreaming() {
    return Get().streaming_manager_global && Get().streaming_ref_assign && Get().streaming_ref_is_bound &&
           Get().streaming_ref_reset && StreamingManager();
}

using VFn = void*;
VFn Slot(void* mgr, std::size_t off) { return Read<void*>(Read<void*>(mgr, 0), off); }

// The loaded object a StreamingRef holds, or null: node {entry, flags}, loaded when bit 59 of the flags is set
// (0xE56BF2), object = entry+0x20.
void* Loaded(const void* ref) {
    void* node = Read<void*>(ref, 0);
    void* entry = Read<void*>(node, 0);
    const auto flags = Read<std::uint64_t>(node, 8);
    return entry && (flags >> 59 & 1) ? Read<void*>(entry, 0x20) : nullptr;
}

// As the body's removal does (0xE6F180) and the game's move (0xE569E3): priority 0 and release if bound, then reset.
void CallRelease(void* mgr, void* ref) {
    __try {
        if (reinterpret_cast<bool(__fastcall*)(void*)>(Get().streaming_ref_is_bound)(ref)) {
            reinterpret_cast<void(__fastcall*)(void*, void*, std::uint8_t)>(Slot(mgr, 0x40))(mgr, ref, 0);
            reinterpret_cast<void(__fastcall*)(void*, void*)>(Slot(mgr, 0x38))(mgr, ref);
        }
        reinterpret_cast<void(__fastcall*)(void*)>(Get().streaming_ref_reset)(ref);
    } __except (EXCEPTION_CONTINUE_SEARCH) {  // inside the engine: let the game crash and dump
    }
}

// Binds ref to an object already loaded (the game's move, 0xE56A50: vf20(mgr, &sc+0x78, object, 5)).
void CallBind(void* mgr, void* ref, void* object) {
    __try {
        reinterpret_cast<void(__fastcall*)(void*, void*, void*, std::uint8_t)>(Slot(mgr, 0x20))(mgr, ref, object, 5);
    } __except (EXCEPTION_CONTINUE_SEARCH) {
    }
}

// State 0 of the game's update (0xE56C47..0xE56C8E), on the body's component: Assign(sc+0x80, def+0x18), request
// with the component's own callback (sc+0x50, sets sc+0x9E), priority 7.
void CallRequest(void* mgr, char* sc, const void* def_ref) {
    __try {
        sc[0x9E] = 0;
        reinterpret_cast<void(__fastcall*)(void*, const void*)>(Get().streaming_ref_assign)(sc + 0x80, def_ref);
        reinterpret_cast<void(__fastcall*)(void*, void*, std::uint8_t, void*, void*)>(Slot(mgr, 0x30))(mgr, sc + 0x80, 1,
                                                                                                     sc + 0x50, nullptr);
        reinterpret_cast<void(__fastcall*)(void*, void*, std::uint8_t)>(Slot(mgr, 0x40))(mgr, sc + 0x80, 7);
    } __except (EXCEPTION_CONTINUE_SEARCH) {
    }
}

// The art parts element of a loaded suit (DSPlayerBodyVariant: +0x20 its type, +0x28 / +0x30 its elements).
void* SuitElement(void* res) {
    const auto n = Read<std::int32_t>(res, 0x28);
    const char* elems = Read<const char*>(res, 0x30);
    for (std::int32_t i = 0; elems && i < n && i < 256; ++i) {
        void* e = Read<void*>(elems, i * 8);
        if (e && Read<std::uint32_t>(e, 0x20) == kBodyVariantTag) return e;
    }
    return nullptr;
}

// Dresses the body in a loaded suit (as the game's state 2 does for the player, without its global calls), then the
// body's component holds a reference to it (+0x78: the one it held before is released right after the new art parts
// are set, then the new one bound, as the game does at 0xE569E3..0xE56A5D). Sets the component's current type
// (+0x6C, +0x6D).
bool Install(void* body, void* res, std::uint8_t type, const char* from) {
    void* mc = Read<void*>(body, 0x5720);
    char* sc = Read<char*>(body, 0x5700);
    void* element = SuitElement(res);
    void* arts = Read<void*>(element, 0x28);
    if (!mc || !sc || !arts || !std::strstr(ClassName(sc), "DSPlayerStreamingControlComponent")) {
        LOG("[outfit] suit %u (%s): no art parts in %p (%s): not installed", type, from, res, ClassName(res));
        return false;
    }
    bool ok;
    // The current type is written before the dress (docs/re/backpack-cover.md): the body's equipment manager reads it
    // when the new art parts arrive, to hide the gear and carrier slots that suit hides. Written after, leaving the
    // private room (suit 2) kept suit 2's hidden slots, and the room hid them only after (2026-12-10 research).
    const char old_type[2] = {sc[0x6C], sc[0x6D]};
    sc[0x6C] = static_cast<char>(type);
    sc[0x6D] = static_cast<char>(type);
    {
        const PartnerScope scope;
        PlayerSlots slots;
        SavePlayerSlots(&slots);
        ok = CallDress(mc, body, arts, type, element);
        RestorePlayerSlots(slots, "when dressed");
    }
    if (!ok) sc[0x6C] = old_type[0], sc[0x6D] = old_type[1];
    if (ok) {
        if (HaveStreaming() && Loaded(sc + 0x78) != res) {
            void* mgr = StreamingManager();
            CallRelease(mgr, sc + 0x78);
            CallBind(mgr, sc + 0x78, res);
        }
    }
    LOG("[outfit] body dressed in suit %u (%s): %s; art parts now %p, its suit reference %s", type, from,
        ok ? "ok" : "FAILED", Read<void*>(body, 0xD8), Loaded(sc + 0x78) == res ? "held" : "NOT held");
    St().boots_logs = 0;
    if (ok) MuteBodyLogic(body, false);  // the new art parts component may have added message slots
    return ok;
}


// The suit the body wears: its component's type, but only while it holds that suit (its +0x78 loaded). The game's
// init sets the type to 3 with nothing loaded (0xE56616), so a body never dressed wears none.
std::uint8_t Wears(const void* body) {
    const char* sc = Read<const char*>(body, 0x5700);
    return sc && Loaded(sc + 0x78) ? Read<std::uint8_t>(sc, 0x6C) : kNoSuit;
}

void CancelPending(char* sc, const char* why) {
    if (St().pending == kNoSuit) return;
    LOG("[outfit] the body's load of suit %u stopped: %s", St().pending, why);
    if (HaveStreaming()) CallRelease(StreamingManager(), sc + 0x80);
    St().pending = kNoSuit;
}

void GiveUp(char* sc, std::uint8_t type, unsigned long long now, const char* why) {
    CancelPending(sc, why);
    St().failed = type;
    St().retry_ms = now + 30000;
}

// The body's component's table of suits (its resource +0x20 count / +0x28 entries of 0x20: +0x08 type, +0x18 the
// suit's StreamingRef), the entry for `type`.
const char* SuitDef(const char* sc, std::uint8_t type) {
    const char* table = Read<const char*>(sc, 0x30);
    const auto n = Read<std::int32_t>(table, 0x20);
    const char* defs = Read<const char*>(table, 0x28);
    for (std::int32_t i = 0; defs && i < n && i < 64; ++i)
        if (Read<std::uint8_t>(defs, i * 0x20 + 8) == type) return defs + i * 0x20;
    return nullptr;
}

void ApplySuit(void* body, void* local, std::uint8_t want, unsigned long long now) {
    char* sc = Read<char*>(body, 0x5700);
    const char* ls = Read<const char*>(local, 0x5700);
    // Without the streaming addresses the body keeps the suit it was made with: dressing it in another would leave
    // it drawing a suit it holds no reference to.
    if (!sc || want >= kNoSuit || !HaveStreaming()) return;
    const auto wears = Wears(body);
    if (St().pending != kNoSuit) {
        if (want != St().pending) return CancelPending(sc, "another suit is wanted now");
        void* res = Loaded(sc + 0x80);
        if (res) {
            if (!std::strstr(ClassName(res), "DSPlayerBodyVariant") || Read<std::uint8_t>(res, 0x20) != want)
                return GiveUp(sc, want, now, "it loaded something else");
            St().pending = kNoSuit;
            const bool ok = Install(body, res, want, "loaded for it");
            CallRelease(StreamingManager(), sc + 0x80);  // the move's second half: +0x80 is not needed any more
            if (ok) {
                St().failed = kNoSuit;
            } else {
                St().failed = want;
                St().retry_ms = now + 30000;
            }
        } else if (now - St().pending_ms > 15000) {
            GiveUp(sc, want, now, "not loaded after 15 s");
        }
        return;
    }
    if (want == wears || (want == St().failed && now < St().retry_ms)) return;
    if (ls && Read<std::uint8_t>(ls, 0x6C) == want) {
        if (void* res = Loaded(ls + 0x78)) {  // the local player wears it: already loaded
            if (!Install(body, res, want, "yours")) GiveUp(sc, want, now, "it could not be installed");
            return;
        }
    }
    const char* def = SuitDef(sc, want);
    if (!def && ls) def = SuitDef(ls, want);  // the same suit table (both made from the player's resource)
    if (!def) {
        if (St().suit_logs++ < 20) LOG("[outfit] suit %u is not in the body's suit table: it keeps suit %u", want, wears);
        St().failed = want;
        St().retry_ms = now + 30000;
        return;
    }
    if (Read<void*>(sc, 0x80)) CallRelease(StreamingManager(), sc + 0x80);  // a stale request
    CallRequest(StreamingManager(), sc, def + 0x18);
    St().pending = want;
    St().pending_ms = now;
    LOG("[outfit] the body's suit %u is being loaded (it wears %u)", want, wears);
}

// The costume bytes, once the body wears the suit they go with: written when they differ; the ModelControl's
// PostUpdate (0xEB8270) applies each one that differs from its applied copy. A camouflage the suit lacks is dropped
// by it (safe); the hair colour indexes its resource's HairApv list with no check (0xEB8386), so one beyond the list
// is not written. The skeleton look shows only on suit variant 0 without camouflage (0xEB8416).
void ApplyCostume(void* body, const Look& look) {
    char* mc = Read<char*>(body, 0x5720);
    if (!mc) return;
    const auto skeleton = static_cast<float>(look.skeleton);
    const auto hairs = Read<std::int32_t>(Read<void*>(mc, 0x30), 0xD8);  // its resource's HairApv count
    const std::uint8_t hair = look.hair <= hairs ? look.hair : Read<std::uint8_t>(mc, 0x2E30);
    if (Read<std::uint8_t>(mc, 0x2E08) == look.camo && Read<std::uint8_t>(mc, 0x2E30) == hair &&
        Read<float>(mc, 0x2E20) == skeleton)
        return;
    if (St().costume_logs++ < 40)
        LOG("[outfit] body's costume: camouflage %u, hair %u%s, skeleton %u (were %u, %u, %.0f)", look.camo, hair,
            hair == look.hair ? "" : " (theirs is beyond this suit's hair list)",
            look.skeleton, Read<std::uint8_t>(mc, 0x2E08), Read<std::uint8_t>(mc, 0x2E30), Read<float>(mc, 0x2E20));
    __try {
        mc[0x2E08] = static_cast<char>(look.camo);
        mc[0x2E30] = static_cast<char>(hair);
        *reinterpret_cast<float*>(mc + 0x2E20) = skeleton;
    } __except (EXCEPTION_EXECUTE_HANDLER) {  // our own stores
    }
}

}  // namespace

bool ReadBoots(void* player, BootsState* out) {
    const char* boots = static_cast<const char*>(FindBoots(player));
    const char* mc = static_cast<const char*>(Read<void*>(player, 0x5720));
    if (!boots || !mc || !ReadMemory(boots + kBootsTarget, out->target.data(), kBootsTargetSize)) return false;
    out->shoe_hide = 0;
    for (std::size_t i = 0; i < 4; ++i)
        if (Read<std::uint64_t>(mc, kShoeSlotMasks[i]) & 1) out->shoe_hide |= static_cast<std::uint8_t>(1u << i);
    return true;
}

void ApplyBoots(void* body, void* local, const BootsState& boots) {
    static bool s_logged_missing = false, s_logged_bad = false;
    BootsState mine;
    char* to = static_cast<char*>(FindBoots(body));
    if (!to || !ReadBoots(local, &mine)) {
        if (!s_logged_missing) LOG("[outfit] boots component not found (body %p, or yours)", to);
        s_logged_missing = true;
        return;
    }
    s_logged_missing = false;
    if (boots.target[1] > kNoBoots || boots.target[2] > kNoBoots) {  // not a type this game knows
        if (!s_logged_bad)
            LOG("[outfit] the partner's boots types %02X/%02X are unknown here: not shown", boots.target[1],
                boots.target[2]);
        s_logged_bad = true;
        return;
    }
    // Sent with the suit the body wears: as they are. Else fitted to the suit it wears: the local player's (it was
    // made with it, or still loads the partner's), or, once the local player changed theirs, the one it keeps.
    const std::uint8_t body_suit = Wears(body);
    const bool their_suit = body_suit != kNoSuit && boots.target[0] == body_suit;
    const bool your_suit =
        body_suit == kNoSuit || body_suit == Read<std::uint8_t>(Read<void*>(local, 0x5700), 0x6C);
    char want[kBootsTargetSize], have[kBootsTargetSize];
    std::memcpy(want, boots.target.data(), sizeof(want));
    const bool have_ok = ReadMemory(to + kBootsTarget, have, sizeof(have));
    if (!their_suit) want[0] = static_cast<char>(your_suit || !have_ok ? mine.target[0] : have[0]);
    if (have_ok && std::memcmp(want, have, sizeof(want)) != 0) {
        const bool ok = CopyBootsTarget(to + kBootsTarget, want);
        // Durability and wear change as you walk: log only a new suit variant or boots type.
        if ((!ok || std::memcmp(want, have, 3) != 0) && St().boots_logs++ < 20) LOG("[outfit] body's boots set: variant %u, types %02X/%02X (were %02X/%02X)%s",
            static_cast<std::uint8_t>(want[0]), static_cast<std::uint8_t>(want[1]), static_cast<std::uint8_t>(want[2]),
            static_cast<std::uint8_t>(have[1]), static_cast<std::uint8_t>(have[2]), ok ? "" : " FAILED");
    }
    char* mc = static_cast<char*>(Read<void*>(body, 0x5720));
    if (!mc) return;
    // Slots 8 and 10 (bits 1, 3) follow the boots; 7 and 9 (bits 0, 2) the suit.
    std::uint8_t suit_hide = mine.shoe_hide & 0x05;
    if (!their_suit && !your_suit) {  // the body's own bits 7 and 9, as they are
        suit_hide = 0;
        if (Read<std::uint64_t>(mc, kShoeSlotMasks[0]) & 1) suit_hide |= 1;
        if (Read<std::uint64_t>(mc, kShoeSlotMasks[2]) & 1) suit_hide |= 4;
    }
    const std::uint8_t hide =
        their_suit ? boots.shoe_hide : static_cast<std::uint8_t>((boots.shoe_hide & 0x0A) | suit_hide);
    for (std::size_t i = 0; i < 4; ++i) {
        const std::size_t off = kShoeSlotMasks[i];
        const std::uint64_t want_bit = (hide >> i) & 1;
        const auto its = Read<std::uint64_t>(mc, off);
        if ((its & 1) == want_bit) continue;
        __try {  // atomic: the engine's own read-modify-writes of these masks can race this; re-checked every frame
            auto* mask = reinterpret_cast<volatile long long*>(mc + off);
            if (want_bit) _InterlockedOr64(mask, 1); else _InterlockedAnd64(mask, ~1LL);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return;
        }
        if (St().boots_logs++ < 20) LOG("[outfit] body's ModelControl slot %zu hide bit 0 -> %llu", (off - 0x5A8) / 8, want_bit);
    }
}

void SyncBoots(void* body, void* local) {
    BootsState mine;
    if (ReadBoots(local, &mine)) ApplyBoots(body, local, mine);
}

bool DressLikePlayer(void* body, void* local) {
    if (!Get().model_control_clear || !Get().entity_set_art_parts || !Get().model_control_variant || !body || !local) {
        LOG("[outfit] addresses missing: the body keeps no suit");
        return false;
    }
    void* ls = Read<void*>(local, 0x5700);  // the local player's DSPlayerStreamingControlComponent
    void* mc = Read<void*>(body, 0x5720);   // the body's DSPlayerModelControlComponent
    if (!std::strstr(ClassName(ls), "DSPlayerStreamingControlComponent") ||
        !std::strstr(ClassName(mc), "DSPlayerModelControlComponent")) {
        LOG("[outfit] components not as expected (%s, %s)", ClassName(ls), ClassName(mc));
        return false;
    }
    void* res = Loaded(static_cast<char*>(ls) + 0x78);
    const auto variant = Read<std::uint8_t>(ls, 0x6C);
    LOG("[outfit] your suit: streaming state %u, variant %u, resource %p (%s)%s", Read<std::uint32_t>(ls, 0x68),
        variant, res, ClassName(res), HaveStreaming() ? "" : "; streaming addresses missing: the body holds no reference");
    if (!res || variant >= kNoSuit) {
        LOG("[outfit] no loaded suit found: the body keeps none");
        return false;
    }
    const bool ok = Install(body, res, variant, "yours");
    return ok;
}

bool ReadLook(void* player, Look* out) {
    const char* sc = Read<const char*>(player, 0x5700);
    const char* mc = Read<const char*>(player, 0x5720);
    if (!sc || !mc) return false;
    const auto state = Read<std::uint32_t>(sc, 0x68);
    const auto suit = Read<std::uint8_t>(sc, 0x6C);
    if ((state != 0 && state != 3) || suit >= kNoSuit) return false;
    const auto skeleton = Read<float>(mc, 0x2E20);
    out->suit = suit;
    out->camo = Read<std::uint8_t>(mc, 0x2E08);
    out->hair = Read<std::uint8_t>(mc, 0x2E30);
    out->skeleton = skeleton >= 0 && skeleton <= 255 && skeleton == static_cast<float>(static_cast<int>(skeleton))
                        ? static_cast<std::uint8_t>(skeleton)
                        : 0;
    if (out->camo > 15) out->camo = 15;
    return true;
}

void ApplyLook(void* body, void* local, const Look& look, unsigned long long now_ms) {
    static bool s_logged = false;
    if (!s_logged && local) {  // once: is the boots block's suit byte the same numbering as the suit?
        BootsState mine;
        if (ReadBoots(local, &mine))
            LOG("[outfit] your suit %u, your boots block's suit byte %u", Read<std::uint8_t>(Read<void*>(local, 0x5700), 0x6C),
                mine.target[0]);
        s_logged = true;
    }
    ApplySuit(body, local, look.suit, now_ms);
    if (Wears(body) == look.suit) ApplyCostume(body, look);
}

namespace {
struct Vec4 {
    float v[4];
};
bool Sane(const Vec4& c) {
    for (float f : c.v)
        if (!std::isfinite(f) || f < 0.0f || f > 1000.0f) return false;
    return true;
}
float Level(const Vec4& c) { return (std::max)({c.v[0], c.v[1], c.v[2]}); }

// The game's light colours: index net::Gear::Light (normal blue, yellow, red, green). The suit strips have no green
// of their own: the battery's is used. False if a table is missing or holds nonsense.
// The guest's own suit is purple: TintOwnSuit writes purple over the game's blue in both colour tables, and keeps
// the game's blue here (the host's body is still drawn blue, and the states are still read by colour).
struct OwnTint {
    bool on = false;
    bodies::SuitColour colour = bodies::SuitColour::purple;  // the colour written over the blue (the player's own)
    char* system = nullptr;
    char* palette = nullptr;
    Vec4 suit_blue{}, battery_blue{};
};
OwnTint g_tint;

bool GameColours(Vec4 suit[4], Vec4 battery[4]) {
    char* system = Read<char*>(Read<char*>(Get().player_system_global, 0), 0x18);
    char* palette = Read<char*>(Read<char*>(Get().battery_palette_global, 0), 0x50);
    if (!Get().player_system_global || !Get().battery_palette_global || !system || !palette) return false;
    for (int i = 0; i < 4; ++i) battery[i] = Read<Vec4>(palette, 0x10 * i);
    for (int i = 0; i < 3; ++i) suit[i] = Read<Vec4>(system, 0x130 + 0x10 * i);
    if (g_tint.on && g_tint.system == system) suit[0] = g_tint.suit_blue;
    if (g_tint.on && g_tint.palette == palette) battery[0] = g_tint.battery_blue;
    suit[3] = battery[3];
    for (int i = 0; i < 4; ++i)
        if (!Sane(suit[i]) || !Sane(battery[i])) return false;
    return true;
}

std::uint8_t Nearest(const Vec4& c, const Vec4 table[4]) {
    int best = 0;
    float best_d = 1e30f;
    for (int i = 0; i < 4; ++i) {
        float d = 0;
        for (int k = 0; k < 3; ++k) d += (c.v[k] - table[i].v[k]) * (c.v[k] - table[i].v[k]);
        if (d < best_d) best_d = d, best = i;
    }
    return static_cast<std::uint8_t>(best);
}

// A player's normal colour (bodies_logic.hpp) at the brightness of the game's blue; blue as is.
Vec4 Tint(const Vec4& blue, bodies::SuitColour c) {
    float rgb[3];
    bodies::TintRgb(c, Level(blue), rgb);
    return c == bodies::SuitColour::blue ? blue : Vec4{{rgb[0], rgb[1], rgb[2], blue.v[3]}};
}
bool g_glow_logged = false;

bool SameColour(const Vec4& a, const Vec4& b) {
    for (int k = 0; k < 4; ++k)
        if (std::fabs(a.v[k] - b.v[k]) > 1e-4f) return false;
    return true;
}

// The item definition of an exoskeleton (the table ModelControl_SetSkeleton searches: [[global]] +0x10 count, +0x18
// definitions, +0x20 the item id). Null for 0 or an id not in the table.
void* SkeletonDef(std::uint8_t id) {
    char* table = Read<char*>(Get().battery_palette_global, 0);
    if (!id || !table) return nullptr;
    const int n = Read<int>(table, 0x10);
    char** defs = Read<char**>(table, 0x18);
    for (int i = 0; defs && i < n && i < 4096; ++i) {
        char* def = Read<char*>(defs, i * sizeof(void*));
        if (def && Read<std::uint8_t>(def, 0x20) == id) return def;
    }
    return nullptr;
}

using SkeletonFn = void(__fastcall*)(void* mc, void* def, bool force);
bool CallSkeleton(void* mc, void* def) {
    __try {
        reinterpret_cast<SkeletonFn>(Get().model_control_skeleton)(mc, def, false);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}


// The body wears the exoskeleton `id` (0: none). Inside a PartnerScope with the player's slots kept (it can make or
// remove the attachment entity); a failed one is retried 5 s later.
void WearSkeleton(void* body, char* mc, std::uint8_t id, unsigned long long now) {
    if (!Get().model_control_skeleton || Read<std::uint8_t>(mc, 0x2DE8) == id) return;
    if (id == St().exo_tried && now - St().exo_tried_ms < 5000) return;
    St().exo_tried = id, St().exo_tried_ms = now;
    void* def = SkeletonDef(id);
    if (id && !def) {
        if (St().exo_logs++ < 10) LOG("[outfit] exoskeleton %u: not in this game's item table: not worn", id);
        return;
    }
    bool ok;
    {
        const PartnerScope scope;
        PlayerSlots slots;
        SavePlayerSlots(&slots);
        ok = CallSkeleton(mc, def);
        RestorePlayerSlots(slots, "when its exoskeleton changed");
    }
    if (St().exo_logs++ < 10)
        LOG("[outfit] the body's exoskeleton: %u (%s): %s", id, id ? "worn" : "none",
            !ok ? "FAILED" : Read<std::uint8_t>(mc, 0x2DE8) == id ? "done" : "the game kept another");
    (void)body;
}
}  // namespace

bool ReadEquipLights(void* local, EquipLights* out) {
    char* mc = Read<char*>(local, 0x5720);
    if (!mc) return false;
    auto wear = [](float f) {
        if (!std::isfinite(f)) return std::uint8_t{0};
        return static_cast<std::uint8_t>(std::lround((std::min)((std::max)(f, 0.0f), 1.0f) * 255.0f));
    };
    out->exo = Read<std::uint8_t>(mc, 0x2DE8);
    out->exo_light = Read<float>(mc, 0x2BA0) > 0.0f;
    out->mask_light = Read<float>(mc, 0x2BA4) > 0.0f;
    // Written only while the oxygen mask (hood type 1, +0x2D01) is worn: an old value otherwise.
    out->mask_open = Read<std::uint8_t>(mc, 0x2D01) == 1 && Read<std::uint8_t>(mc, 0x2E5B) != 0;
    out->exo_wear = wear(Read<float>(mc, 0x2E70));
    out->mask_wear = wear(Read<float>(mc, 0x2E6C));
    return true;
}

bool ReadSuitLights(void* local, std::uint8_t* suit, std::uint8_t* battery) {
    char* mine = Read<char*>(local, 0x5720);
    Vec4 suit_colours[4], battery_colours[4];
    if (!mine || !GameColours(suit_colours, battery_colours)) return false;
    *suit = Nearest(Read<Vec4>(mine, 0x2BB0), suit_colours);
    *battery = Nearest(Read<Vec4>(mine, 0x2B30), battery_colours);
    return true;
}

namespace {

// entity+0x22F the compartment shadow flag; children: +0x88 the first, +0x90 the next sibling. Counts the flagged ones.
int CountCompartment(const char* e, int depth, int* seen) {
    int n = 0;
    for (; e && *seen < 512; e = Read<const char*>(e, 0x90)) {
        ++*seen;
        n += Read<std::uint8_t>(e, 0x22F) ? 1 : 0;
        if (depth < 6) n += CountCompartment(Read<const char*>(e, 0x88), depth + 1, seen);
        if (depth == 0) break;  // the body itself: not its siblings
    }
    return n;
}

void CallCompartment(void* entity, std::uint8_t recursive) {
    __try {
        reinterpret_cast<void(__fastcall*)(void*, std::uint8_t, std::uint8_t)>(Get().compartment_shadow_set)(entity, 0,
                                                                                                         recursive);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// The flag, the model's flag bit (+0x1B0 bit 17) and its shadow mask ((+0x34 >> 17) & 0x1F: bit 0 the compartment
// map, 1..3 the sun cascades, 4 local lights).
void ShadowState(const char* e, char* out, std::size_t size) {
    const char* model = Read<const char*>(e, 0x70);
    std::snprintf(out, size, "flag %u, model flag %u, shadow mask %02X", Read<std::uint8_t>(e, 0x22F),
                  (Read<std::uint32_t>(model, 0x1B0) >> 17) & 1, (Read<std::uint32_t>(model, 0x34) >> 17) & 0x1F);
}


}  // namespace

// The parts check: every entity under yours and under the body (first child +0x88, next sibling +0x90), named by
// its class, its resource's class and the resource's GUID (entity+0x68 a StreamingRef: [[+0x68]]+0x10 the GUID,
// +0x20 the resource). What one has and the other lacks is logged when it changes (a piece missing on the body,
// like the backpack's cover).
void ListParts(const char* e, int depth, int* seen, std::map<std::string, std::uint32_t>* out) {
    for (; e && *seen < 512; e = Read<const char*>(e, 0x90)) {
        ++*seen;
        const char* entry = Read<const char*>(Read<const char*>(e, 0x68), 0);
        const void* res = Read<const void*>(entry, 0x20);
        std::uint8_t g[8] = {};
        if (entry) ReadMemory(entry + 0x10, g, sizeof(g));
        char key[200];
        std::snprintf(key, sizeof(key), "%s/%s/%02X%02X%02X%02X%02X%02X%02X%02X", ClassName(e), res ? ClassName(res) : "-",
                      g[0], g[1], g[2], g[3], g[4], g[5], g[6], g[7]);
        if (depth > 0) ++(*out)[key];
        if (depth < 6) ListParts(Read<const char*>(e, 0x88), depth + 1, seen, out);
        if (depth == 0) break;
    }
}

void CheckParts(void* body, void* local, unsigned long long now) {
    if (now - St().parts_ms < 2000) return;
    St().parts_ms = now;
    std::map<std::string, std::uint32_t> b, y;
    int sb = 0, sy = 0;
    ListParts(static_cast<const char*>(body), 0, &sb, &b);
    ListParts(static_cast<const char*>(local), 0, &sy, &y);
    std::string only_yours, only_body;
    for (const auto& [k, n] : y)
        if (auto it = b.find(k); it == b.end() || it->second < n)
            only_yours += " [" + k + " x" + std::to_string(n - (it == b.end() ? 0 : it->second)) + "]";
    for (const auto& [k, n] : b)
        if (auto it = y.find(k); it == y.end() || it->second < n)
            only_body += " [" + k + " x" + std::to_string(n - (it == y.end() ? 0 : it->second)) + "]";
    const std::string line = "yours " + std::to_string(sy - 1) + ", the body's " + std::to_string(sb - 1) +
                             "; only on you:" + (only_yours.empty() ? " -" : only_yours) +
                             "; only on the body:" + (only_body.empty() ? " -" : only_body);
    if (line == St().parts_logged) return;
    St().parts_logged = line;
    LOG("[outfit] parts: %s", line.c_str());
}

void KeepNormalShadows(void* body, void* local, unsigned long long now_ms) {
    CheckParts(body, local, now_ms);
    if (!body || !Get().compartment_shadow_set || now_ms - St().shadow_ms < 250) return;
    St().shadow_ms = now_ms;
    int seen = 0;
    const int flagged = CountCompartment(static_cast<const char*>(body), 0, &seen);
    if (flagged) {
        CallCompartment(body, 1);  // the body and its children
        CallCompartment(body, 0);  // and the entities in its own list
        if (St().shadow_clears < 20)
            LOG("[outfit] the body's compartment shadow flag was set on %d of %d entities: cleared (it casts normal "
                "shadows)", flagged, seen);
        ++St().shadow_clears;
    }
    char b[96], y[96], line[256];
    ShadowState(static_cast<const char*>(body), b, sizeof(b));
    ShadowState(static_cast<const char*>(local), y, sizeof(y));
    std::snprintf(line, sizeof(line), "body: %s; yours: %s", b, y);
    if (St().shadow_logged != line) {
        St().shadow_logged = line;
        LOG("[outfit] shadows: %s", line);
    }
}

std::atomic<std::uint8_t> g_suit_choice{0};
void SetSuitChoice(std::uint8_t choice) { g_suit_choice.store(choice <= bodies::kSuitColourChoices ? choice : 0); }
std::uint8_t SuitChoice() { return g_suit_choice.load(); }

void TintOwnSuit(bodies::SuitColour own) {
    char* system = Read<char*>(Read<char*>(Get().player_system_global, 0), 0x18);
    char* palette = Read<char*>(Read<char*>(Get().battery_palette_global, 0), 0x50);
    if (!Get().player_system_global || !Get().battery_palette_global || !system || !palette) return;
    const Vec4 suit = Read<Vec4>(system, 0x130), battery = Read<Vec4>(palette, 0);
    // Whether a table still holds the tint this wrote (with the colour it was written in).
    const auto ours = [](const Vec4& now, const Vec4& blue) { return SameColour(now, Tint(blue, g_tint.colour)); };
    if (own == bodies::SuitColour::blue || (g_tint.on && g_tint.colour != own)) {
        // Back to the game's blue: the role changed (host / off), or this guest's player number did (three players:
        // the slot from the host's WELCOME); a new colour is written below on the next call.
        if (g_tint.on && g_tint.system == system && ours(suit, g_tint.suit_blue))
            std::memcpy(system + 0x130, &g_tint.suit_blue, sizeof(Vec4));
        if (g_tint.on && g_tint.palette == palette && ours(battery, g_tint.battery_blue))
            std::memcpy(palette, &g_tint.battery_blue, sizeof(Vec4));
        g_tint = OwnTint{};
        return;
    }
    if (!Sane(suit) || !Sane(battery)) return;
    // A table that is not ours yet (the first time, or the game made it again): its blue is the game's.
    const bool suit_ours = g_tint.on && g_tint.system == system && ours(suit, g_tint.suit_blue);
    const bool battery_ours = g_tint.on && g_tint.palette == palette && ours(battery, g_tint.battery_blue);
    if (suit_ours && battery_ours) return;
    if (!suit_ours) g_tint.suit_blue = suit, g_tint.system = system;
    if (!battery_ours) g_tint.battery_blue = battery, g_tint.palette = palette;
    g_tint.on = true;
    g_tint.colour = own;
    const Vec4 ps = Tint(g_tint.suit_blue, own), pb = Tint(g_tint.battery_blue, own);
    std::memcpy(system + 0x130, &ps, sizeof(Vec4));
    std::memcpy(palette, &pb, sizeof(Vec4));
    LOG("[outfit] your suit's blue is %s: strips %.2f %.2f %.2f, battery %.2f %.2f %.2f",
        bodies::SuitColourName(own), ps.v[0], ps.v[1], ps.v[2],
        pb.v[0], pb.v[1], pb.v[2]);
}

void ApplySuitGlow(void* body, void* local, const BodyLights& lights, unsigned long long now) {
    char* mc = Read<char*>(body, 0x5720);
    char* mine = Read<char*>(local, 0x5720);
    if (!mc || !mine) return;
    Vec4 life = Read<Vec4>(mine, 0x2BB0), battery = Read<Vec4>(mine, 0x2B30);
    Vec4 suit_colours[4], battery_colours[4];
    const bool tables = GameColours(suit_colours, battery_colours);
    if (!g_glow_logged) {
        g_glow_logged = true;
        LOG("[outfit] your suit lights: strips %.2f %.2f %.2f w %.2f, battery %.2f %.2f %.2f w %.2f; colour tables %s",
            life.v[0], life.v[1], life.v[2], life.v[3], battery.v[0], battery.v[1], battery.v[2], battery.v[3],
            tables ? "found" : "NOT found");
        if (tables)
            for (int i = 0; i < 4; ++i)
                LOG("[outfit]   light %d: strips %.2f %.2f %.2f w %.2f, battery %.2f %.2f %.2f w %.2f", i,
                    suit_colours[i].v[0], suit_colours[i].v[1], suit_colours[i].v[2], suit_colours[i].v[3],
                    battery_colours[i].v[0], battery_colours[i].v[1], battery_colours[i].v[2], battery_colours[i].v[3]);
    }
    if (lights.partner && tables) {  // their state, in the game's colours; normal in the player's own
        life = suit_colours[lights.suit & 3];
        battery = battery_colours[lights.battery & 3];
        if (lights.suit == 0) life = Tint(suit_colours[0], lights.colour);
        if (lights.battery == 0) battery = Tint(battery_colours[0], lights.colour);
    } else if (lights.tint_yours && tables) {  // a stand-in with your lights: your state, in its own player's colour
        if (Nearest(life, suit_colours) == 0) life = Tint(suit_colours[0], lights.colour);
        if (Nearest(battery, battery_colours) == 0) battery = Tint(battery_colours[0], lights.colour);
    }
    if (!Sane(life) || !Sane(battery)) return;
    const float intensity = 1.0f;  // the battery lights' damage / empty curve is the partner's, not known here
    // The body's lock: its component dispatch (the ModelControl's PostUpdate reading these) holds it.
    auto* lock = reinterpret_cast<CRITICAL_SECTION*>(static_cast<char*>(body) + 0x2A8);
    EnterCriticalSection(lock);
    std::memcpy(mc + 0x2BB0, &life, sizeof(Vec4));
    std::memcpy(mc + 0x2B30, &battery, sizeof(Vec4));
    std::memcpy(mc + 0x2B50, &intensity, sizeof(float));
    LeaveCriticalSection(lock);

    // The gear: the exoskeleton worn, its light and the mask's (both in the battery colour above), their wear; the
    // backpack's batteries in the same colour.
    EquipLights equip;
    if (lights.have_equip)
        equip = lights.equip;
    else if (!ReadEquipLights(local, &equip))
        return;
    WearSkeleton(body, mc, equip.exo, now);
    const float exo_gate = equip.exo_light ? 1.0f : 0.0f, mask_gate = equip.mask_light ? 1.0f : 0.0f;
    const float exo_wear = equip.exo_wear / 255.0f, mask_wear = equip.mask_wear / 255.0f;
    EnterCriticalSection(lock);
    std::memcpy(mc + 0x2BA0, &exo_gate, sizeof(float));
    std::memcpy(mc + 0x2BA4, &mask_gate, sizeof(float));
    std::memcpy(mc + 0x2E70, &exo_wear, sizeof(float));
    std::memcpy(mc + 0x2E6C, &mask_wear, sizeof(float));
    mc[0x2E5B] = equip.mask_open ? 1 : 0;  // the hood's own update shows the shield from it (0xEC53E0)
    LeaveCriticalSection(lock);
    SetBackpackLight(body, battery.v);
}

void ForgetLook() {
    g_glow_logged = false;
    BodyLook& l = St();
    l.exo_tried = 0, l.exo_tried_ms = 0;
    l.pending = kNoSuit;
    l.pending_ms = 0;
    l.failed = kNoSuit;
    l.retry_ms = 0;
    l.suit_logs = 0;
    l.costume_logs = 0;
}

}  // namespace ds2coop::game
