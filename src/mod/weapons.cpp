#include "mod/weapons.hpp"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

#include "mod/cargo.hpp"
#include "mod/bodies_logic.hpp"
#include "mod/game.hpp"
#include "mod/log.hpp"

namespace ds2coop::game {

namespace {

template <class T>
T Read(const void* base, std::size_t off) {
    T v{};
    if (base) ReadMemory(static_cast<const char*>(base) + off, &v, sizeof(v));
    return v;
}

// DSWeaponEntity: +0x2180 its definition, +0x98 bit 1 visible, +0x366 / +0x367 shown, +0xC0 its mover (+0xD0 the
// helper it hangs on). Definition: +0x20 the weapon id (0xE2 none), +0x3A, +0x70 its kind, helper pairs (16 bytes each,
// then the second helper 16 bytes on): +0x96 on the backpack, +0xF6 on the body / holster, +0x136 in the hand.
constexpr std::uint16_t kNoWeapon = 0xE2;
constexpr std::uint8_t kMainWeapon = 10, kHandgun = 11;

enum class Place : std::uint8_t { none, hidden, hand, backpack, holster, body };
const char* PlaceName(Place p) {
    switch (p) {
        case Place::hidden: return "hidden";
        case Place::hand: return "in the hand";
        case Place::backpack: return "on the backpack";
        case Place::holster: return "in the holster";
        case Place::body: return "on the body";
        default: return "nowhere";
    }
}

struct Gun {
    std::uint32_t key = 0;
    void* copy = nullptr;  // the display copy it stands for
    std::uint16_t id = 0;
    void* weapon = nullptr;
    std::uint8_t flags = 0xFF;  // the piece's flags last applied (0xFF: none yet)
    Place place = Place::none;
};
// Per body slot (game::CurrentBodySlot): each body's guns are its own.
struct Guns {
    std::vector<Gun> guns;
    void* body = nullptr;
    unsigned long long failed_ms = 0;
    // The built-in tools made for the body (issue #11): the body's inventory never makes its own (its init is muted),
    // so entry i's tool is made by the weapon id of yours. Index 1..7.
    void* tools[8] = {};
    void* tools_body = nullptr;
    unsigned long long tool_failed_ms = 0;
};
Guns g_gun_sets[bodies::kSlots];
Guns& St() { return g_gun_sets[CurrentBodySlot()]; }
int g_logs = 0;
int g_tool_logs = 0;  // the tools' own count, so the guns' lines cannot use it up (2026-12-11: they did by 13:21)

bool NonZero(const char* def, std::size_t off) {
    return Read<std::uint64_t>(def, off) || Read<std::uint64_t>(def, off + 8);
}

// The body's DSBackpackComponent (the equipment manager's +0xB50 link to its +0x20) and the handgun holster entity
// (its +0x238 link), or null.
char* BackpackOf(void* body) {
    void* eqm = FindComponent(body, "DSPlayerEquipmentManageComponent");
    char* link = Read<char*>(eqm, 0xB50);
    char* comp = link ? link - 0x20 : nullptr;
    return comp && IsClass(comp, "DSBackpackComponent") ? comp : nullptr;
}
void* HolsterOf(void* body) {
    void* eqm = FindComponent(body, "DSPlayerEquipmentManageComponent");
    char* link = Read<char*>(eqm, 0x238);
    return link ? link - 0x20 : nullptr;
}

const float kIdentity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

using CreateFn = void*(__fastcall*)(std::uint16_t, const WorldTransform*);
using SetUserFn = void(__fastcall*)(void*, void*, std::uint8_t, std::uint8_t);
using Flag40Fn = void(__fastcall*)(void*, std::uint8_t);
using AttachFn = void(__fastcall*)(void*, const void*, void*, const void*, const float*, int);
using AnimFn = void(__fastcall*)(void*, int, std::uint8_t, std::uint8_t, std::uint8_t);
using HolsterFn = void(__fastcall*)(void*, void*);

// Each game call alone (no C++ objects next to __try). A fault is logged and the gun left as it is.
void* CallCreate(std::uint16_t id, const WorldTransform* at) {
    __try {
        return reinterpret_cast<CreateFn>(Get().weapon_create_by_id)(id, at);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}
bool CallSetUser(void* w, void* body, std::uint8_t flag40) {
    __try {
        reinterpret_cast<SetUserFn>(Get().equip_set_user)(w, body, 1, 0);
        reinterpret_cast<Flag40Fn>(Get().entity_set_flag40)(w, flag40);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool CallAttach(void* w, const char* def, std::size_t pair, void* parent, int mode) {
    __try {
        reinterpret_cast<AttachFn>(Get().equip_attach_helper)(w, def + pair, parent, def + pair + 0x10, kIdentity, mode);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool CallHolster(void* backpack, void* w) {
    __try {
        reinterpret_cast<HolsterFn>(Get().weapon_holster)(backpack, w);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool CallHang(void* w) {
    __try {
        reinterpret_cast<AnimFn>(Get().equip_set_anim)(w, 5, 2, 0, 1);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool Have() {
    const Addresses& a = Get();
    return a.weapon_create_by_id && a.weapon_holster && a.equip_attach_helper && a.equip_set_anim &&
           a.equip_set_user && a.entity_set_flag40;
}

// Where the gun goes, by its piece's flags and its definition: the game's own rules (0xF358C0's backpack branch,
// its holster / body branch with the body as the parent, the player state's hand attach). Under the body's lock.
Place PlaceGun(void* body, Gun& g, std::uint8_t flags) {
    void* w = g.weapon;
    const char* def = Read<const char*>(w, 0x2180);
    if (!def) return Place::none;
    const auto kind = Read<std::uint8_t>(def, 0x70), k3a = Read<std::uint8_t>(def, 0x3A);
    auto* shown = static_cast<std::uint8_t*>(w) + 0x366;
    // In the hand first: the kind rules below are the backpack's (0xF358C0 hides tools such as the repair spray, gun
    // 121, when put away). 2026-12-19: the partner's spray, in their hand (flags 2), stayed hidden on the copy.
    if ((flags & net::kCargoInHand) && !(flags & net::kCargoWeaponHidden) && NonZero(def, 0x136)) {
        if (!CallAttach(w, def, 0x136, body, 0)) return Place::none;
        *shown = 1;
        return Place::hand;
    }
    if ((flags & net::kCargoWeaponHidden) || kind == 4 || k3a == 0x20 || k3a == 0x25 || k3a == 5) {
        *shown = 0;
        return Place::hidden;
    }
    char* bp = BackpackOf(body);
    Place p = Place::none;
    if (bp && NonZero(def, 0x96) && Read<std::uint8_t>(bp, 0x216)) {  // the backpack branch: parent [bp+0x48]
        if (CallHolster(bp, w)) p = Place::backpack;
    } else if (NonZero(def, 0xF6)) {  // the holster (handguns) or the body itself
        void* holster = kind == 2 ? HolsterOf(body) : nullptr;
        if (CallAttach(w, def, 0xF6, holster ? holster : body, 1)) p = holster ? Place::holster : Place::body;
    }
    if (p == Place::none) {
        *shown = 0;
        return Place::hidden;
    }
    *shown = 1;
    CallHang(w);
    return p;
}

void RemoveGun(Gun& g, bool remove) {
    if (g.weapon && remove) RemoveEntity(g.weapon, false);
    g.weapon = nullptr;
}

// The climbing anchor's aim (DSThrowablePileBehaviorComponent, docs/re/anchor-rope.md), log only: does a copy hold one, and what do
// the aim (+0x4D0) and its two animation values (0x1FF9B90) do on your own and on the copy's.
struct AnchorAim {
    const void* weapon = nullptr;
    std::uint8_t aims = 0, on = 0;
    float number = 0;
    bool operator==(const AnchorAim&) const = default;
};
void LogAim(const char* who, void* w, AnchorAim* last) {
    const void* comp = w ? FindComponent(w, "DSThrowablePileBehaviorComponent") : nullptr;
    AnchorAim a;
    if (comp) {
        const char* graph = Read<const char*>(w, 0x1DA0);  // + 0x20: its variables at +0x58, 0x40 each, the value at +0x20
        const char* vars = graph ? Read<const char*>(graph - 0x20, 0x58) : nullptr;
        const auto at = [&](std::size_t index) { return Read<std::int32_t>(w, index) * std::ptrdiff_t{0x40} + 0x20; };
        a = {w, Read<std::uint8_t>(comp, 0x4D0), Read<std::uint8_t>(vars, at(0x1E24)), Read<float>(vars, at(0x1E2C))};
    }
    if (a == *last) return;
    *last = a;
    static int s_logs = 0;
    if (s_logs++ >= 80) return;
    if (!a.weapon) return LOG("[anchor] %s: no anchor in the hand", who);
    LOG("[anchor] %s %p (%s): aiming %d, its animation's switch %d, number %g", who, w, ClassName(w), a.aims, a.on, a.number);
}
AnchorAim g_my_aim, g_copy_aim[bodies::kSlots];

}  // namespace

void ApplyWeapons(void* body, unsigned long long now) {
    if (!body || !Have()) return;
    if (body != St().body) {  // another body: the last one's guns went with it
        St().guns.clear();
        St().body = body;
    }
    std::vector<std::pair<void*, net::CargoPiece>> shown;
    ShownPieces(&shown);
    // The guns wanted: shown pieces in the weapon slots whose copy has a weapon definition.
    std::vector<Gun> want;
    for (const auto& [copy, piece] : shown) {
        // A drawn gun may sit in a hand slot: one flagged in the hand counts wherever it is.
        if (piece.slot != kMainWeapon && piece.slot != kHandgun && !(piece.flags & net::kCargoInHand)) continue;
        const auto id = Read<std::uint16_t>(Read<const void*>(copy, 0xC0), 0x20);
        if (!id || id == kNoWeapon) continue;
        Gun g;
        g.key = piece.key, g.copy = copy, g.id = id;
        g.flags = piece.flags;  // the wanted flags, for now
        want.push_back(g);
    }
    // Gone, or now another gun: removed.
    for (auto it = St().guns.begin(); it != St().guns.end();) {
        bool keep = false;
        for (const Gun& w : want) keep |= w.key == it->key && w.id == it->id;
        if (keep) {
            ++it;
            continue;
        }
        if (g_logs++ < 40) LOG("[weapons] the body's gun %u (piece %08X) removed", it->id, it->key);
        RemoveGun(*it, true);
        it = St().guns.erase(it);
    }
    WorldTransform at{};
    GetWorldTransform(body, &at);
    auto* lock = reinterpret_cast<CRITICAL_SECTION*>(static_cast<char*>(body) + 0x2A8);
    for (const Gun& w : want) {
        Gun* g = nullptr;
        for (Gun& h : St().guns) g = h.key == w.key ? &h : g;
        if (!g) {
            if (St().failed_ms && now - St().failed_ms < 5000) continue;  // a failed make: tried again 5 s later
            void* weapon;
            {
                const PartnerScope scope;
                PlayerSlots slots;
                SavePlayerSlots(&slots);
                weapon = CallCreate(w.id, &at);
                RestorePlayerSlots(slots, "when a gun was made for it");
            }
            if (!weapon) {
                St().failed_ms = now;
                if (g_logs++ < 40) LOG("[weapons] the body's gun %u (piece %08X): could not be made", w.id, w.key);
                continue;
            }
            EnterCriticalSection(lock);
            const bool user = CallSetUser(weapon, body, (Read<std::uint64_t>(body, 0x98) >> 40) & 1);
            LeaveCriticalSection(lock);
            Gun made = w;
            made.weapon = weapon, made.flags = 0xFF;
            St().guns.push_back(made);
            g = &St().guns.back();
            if (g_logs++ < 40)
                LOG("[weapons] the body's gun %u (piece %08X) made: %p (%s)%s", w.id, w.key, weapon, ClassName(weapon),
                    user ? "" : "; its user could not be set");
        }
        g->copy = w.copy;
        if (g->flags == w.flags) continue;
        EnterCriticalSection(lock);
        const Place p = PlaceGun(body, *g, w.flags);
        LeaveCriticalSection(lock);
        if (p != g->place && g_logs++ < 40)
            LOG("[weapons] the body's gun %u (piece %08X): %s (flags %X)", g->id, g->key, PlaceName(p), w.flags);
        g->place = p, g->flags = w.flags;
    }
    void* in_hand = nullptr;
    for (const Gun& g : St().guns)
        if (g.place == Place::hand && FindComponent(g.weapon, "DSThrowablePileBehaviorComponent")) in_hand = g.weapon;
    LogAim("the copy's", in_hand, &g_copy_aim[CurrentBodySlot()]);
}

void* BodyGun(int slot, std::uint16_t id) {
    if (slot < 0 || slot >= bodies::kSlots) return nullptr;
    for (const Gun& g : g_gun_sets[slot].guns)
        if (g.id == id && g.weapon) return g.weapon;
    return nullptr;
}

void ForgetWeapons(bool remove) {
    for (void*& t : St().tools) {
        if (t && remove) RemoveEntity(t, false);
        t = nullptr;
    }
    if (St().guns.empty()) return;
    for (Gun& g : St().guns) RemoveGun(g, remove);
    LOG("[weapons] the body's %zu gun(s) %s", St().guns.size(), remove ? "removed" : "let go with it");
    St().guns.clear();
}

namespace {
constexpr const char* kToolNames[7] = {"Strand", "blood boomerang", "urination", "Dollman", "Magellan 1", "Magellan 2",
                                       "Magellan 3"};
// The weapon entity of inventory weapon entry i, and whether it sits on its definition's hand helper.
char* ToolEntity(void* player, int i, const char** def_out, bool* in_hand) {
    const char* inv = Read<const char*>(player, 0x56D0);
    char* w = inv ? Read<char*>(inv + 0xC0 + i * 0x40, 0x20) : nullptr;
    const char* def = w ? Read<const char*>(w, 0x2180) : nullptr;
    if (!w || !def) return nullptr;
    std::uint8_t hand[16] = {}, helper[16] = {};
    ReadMemory(Read<const char*>(w, 0xC0) + 0xD0, hand, 16);
    ReadMemory(def + 0x136, helper, 16);
    static const std::uint8_t kZero[16] = {};
    *in_hand = std::memcmp(hand, helper, 16) == 0 && std::memcmp(helper, kZero, 16) != 0;
    *def_out = def;
    return w;
}
}  // namespace

std::uint32_t ToolsInHand(void* player) {
    std::uint32_t mask = 0;
    for (int i = 1; i <= 7; ++i) {
        const char* def = nullptr;
        bool in_hand = false;
        char* w = ToolEntity(player, i, &def, &in_hand);
        if (w && in_hand && Read<std::uint8_t>(w, 0x366) && (Read<std::uint64_t>(w, 0x98) & 2)) mask |= 1u << (i - 1);
    }
    return mask;
}

// The weapon you really hold and see: a DSWeaponEntity directly on you, visible, hung on its hand helper. 2026-12-11
// (daced48): your built-in tool entry 1 (the Strand) is in the hand with its three parts never visible; the Strand you
// see is another DSWeaponEntity (resource A846B56C...) with the rope below it. The copy was made from the first.
const char* HeldEntity(void* me) {
    int n = 0;
    for (const char* c = Read<const char*>(me, 0x88); c && n < 256; c = Read<const char*>(c, 0x90), ++n) {
        if (!IsClass(c, "DSWeaponEntity") || !(Read<std::uint64_t>(c, 0x98) & 2)) continue;
        const char* def = Read<const char*>(c, 0x2180);
        std::uint8_t hand[16] = {}, helper[16] = {};
        if (!def || !ReadMemory(Read<const char*>(c, 0xC0) + 0xD0, hand, 16) || !ReadMemory(def + 0x136, helper, 16)) continue;
        if (std::memcmp(hand, helper, 16) == 0 && NonZero(def, 0x136) &&
            !(Read<std::uint64_t>(c, 0x98) & 0x10000)) return c;
    }
    return nullptr;
}

void LogAnchorAim(void* player) { LogAim("yours", player ? const_cast<char*>(HeldEntity(player)) : nullptr, &g_my_aim); }

void* HeldWeapon(void* player) { return player ? const_cast<char*>(HeldEntity(player)) : nullptr; }

std::uint16_t HeldWeaponId(void* player) {
    const char* def = player ? Read<const char*>(HeldEntity(player), 0x2180) : nullptr;
    const auto id = def ? Read<std::uint16_t>(def, 0x20) : std::uint16_t{0};
    return id == kNoWeapon ? 0 : id;
}

// The tool made for the body for entry i, made now if wanted and missing (by `held_id`, the weapon id of the tool its
// player holds, or else of your own entry i).
char* MadeTool(void* body, int i, bool want, std::uint16_t held_id, const char** def_out, bool* in_hand) {
    Guns& st = St();
    if (body != st.tools_body) {  // another body: the last one's tools went with it
        for (void*& t : st.tools) t = nullptr;
        st.tools_body = body;
    }
    if (char* w = static_cast<char*>(st.tools[i])) {
        const char* def = Read<const char*>(w, 0x2180);
        if (!def) return nullptr;
        std::uint8_t hand[16] = {}, helper[16] = {};
        ReadMemory(Read<const char*>(w, 0xC0) + 0xD0, hand, 16);
        ReadMemory(def + 0x136, helper, 16);
        *in_hand = std::memcmp(hand, helper, 16) == 0;
        *def_out = def;
        return w;
    }
    if (!want || !Have()) return nullptr;
    const unsigned long long now = GetTickCount64();
    if (st.tool_failed_ms && now - st.tool_failed_ms < 5000) return nullptr;
    const char* your_def = nullptr;
    bool unused = false;
    const auto entry_id = ToolEntity(LocalPlayerEntity(), i, &your_def, &unused)
                              ? Read<std::uint16_t>(your_def, 0x20) : std::uint16_t{0};
    const auto id = held_id && held_id != kNoWeapon ? held_id : entry_id;
    if (g_tool_logs++ < 40)
        LOG("[weapons] the body's %s: your entry's weapon id %u, the one in its player's hand %u: made from %u", kToolNames[i - 1],
            entry_id, held_id, id);
    if (!id || id == kNoWeapon) {
        st.tool_failed_ms = now;
        if (g_tool_logs++ < 40) LOG("[weapons] the body's %s: your own is not found, so its weapon id is not known", kToolNames[i - 1]);
        return nullptr;
    }
    WorldTransform at{};
    GetWorldTransform(body, &at);
    void* w;
    {
        const PartnerScope scope;
        PlayerSlots slots;
        SavePlayerSlots(&slots);
        w = CallCreate(id, &at);
        RestorePlayerSlots(slots, "when a tool was made for it");
    }
    if (!w) {
        st.tool_failed_ms = now;
        if (g_tool_logs++ < 40) LOG("[weapons] the body's %s (weapon %u): could not be made", kToolNames[i - 1], id);
        return nullptr;
    }
    auto* lock = reinterpret_cast<CRITICAL_SECTION*>(static_cast<char*>(body) + 0x2A8);
    EnterCriticalSection(lock);
    const bool user = CallSetUser(w, body, (Read<std::uint64_t>(body, 0x98) >> 40) & 1);
    LeaveCriticalSection(lock);
    st.tools[i] = w;
    if (g_tool_logs++ < 40)
        LOG("[weapons] the body's %s made (weapon %u): %p%s", kToolNames[i - 1], id, w, user ? "" : "; its user could not be set");
    *def_out = Read<const char*>(w, 0x2180);
    *in_hand = false;
    return *def_out ? static_cast<char*>(w) : nullptr;
}

// One line comparing a tool entity with its owner (2026-12-11: the copy's Strand stayed unseen with +0x366 / +0x367 and
// the visible bit set): flags +0x98, shown bytes, hidden override, parent, children, distance from its owner, and
// whether its mover's hand id matches the definition's hand helper.
std::string ToolState(const char* w, void* owner) {
    if (!w) return "none";
    const char* def = Read<const char*>(w, 0x2180);
    std::uint8_t hand[16] = {}, helper[16] = {};
    ReadMemory(Read<const char*>(w, 0xC0) + 0xD0, hand, 16);
    if (def) ReadMemory(def + 0x136, helper, 16);
    int kids = 0;
    std::string kid_flags;  // each child's class and +0x98 (872cdf9: the Strand entities matched; their parts next)
    for (const char* c = Read<const char*>(w, 0x88); c && kids < 64; c = Read<const char*>(c, 0x90), ++kids)
        if (kid_flags.size() < 300) {
            char k[96];
            std::snprintf(k, sizeof(k), " [%s %016llX%s]", ClassName(c), static_cast<unsigned long long>(Read<std::uint64_t>(c, 0x98)),
                          Read<const char*>(c, 0x88) ? " +" : "");
            kid_flags += k;
        }
    WorldTransform a{}, b{};
    GetWorldTransform(const_cast<char*>(w), &a);
    GetWorldTransform(owner, &b);
    const double d = std::sqrt((a.pos[0] - b.pos[0]) * (a.pos[0] - b.pos[0]) + (a.pos[1] - b.pos[1]) * (a.pos[1] - b.pos[1]) +
                               (a.pos[2] - b.pos[2]) * (a.pos[2] - b.pos[2]));
    const void* parent = Read<const void*>(w, 0x80);
    char buf[700];
    std::snprintf(buf, sizeof(buf), "flags %016llX shown %u/%u override %d parent %s%s, %d child(ren), %.2f m from its owner, hand %s;%s",
                  static_cast<unsigned long long>(Read<std::uint64_t>(w, 0x98)), Read<std::uint8_t>(w, 0x366),
                  Read<std::uint8_t>(w, 0x367), EntityHiddenOverride(w) ? 1 : 0, parent ? ClassName(parent) : "-",
                  parent == owner ? " (the owner)" : "", kids, d, std::memcmp(hand, helper, 16) == 0 ? "matches" : "differs",
                  kid_flags.c_str());
    return buf;
}

void LogPlayerList(unsigned long long now) {
    static unsigned long long s_ms = 0;
    static std::string s_last;
    static int s_logs = 0;
    if (s_logs >= 40 || now - s_ms < 1000 || !Get().player_list_global) return;
    s_ms = now;
    const char* mgr = Read<const char*>(Get().player_list_global, 0);
    const auto n = Read<std::int32_t>(mgr, 0x38);
    const char* const* list = Read<const char* const*>(mgr, 0x40);
    void* me = LocalPlayerEntity();
    std::string line;
    char b[160];
    const char* first_pad0 = nullptr;
    for (int i = 0; list && i < n && i < 16; ++i) {
        const char* p = Read<const char*>(list, i * 8);
        const auto pad = Read<std::int32_t>(p, 0x70);
        const char* e = Read<const char*>(p, 0x48);
        if (!first_pad0 && pad == 0) first_pad0 = e;
        std::snprintf(b, sizeof(b), " [%d: pad %d, entity %p%s, inventory %p]", i, pad, e, e == me ? " (you)" : "",
                      Read<const void*>(e, 0x56D0));
        line += b;
    }
    std::snprintf(b, sizeof(b), "; you %p, inventory %p; the wheel's player (first pad 0) is %s", me,
                  Read<const void*>(me, 0x56D0), !first_pad0 ? "none" : first_pad0 == me ? "you" : "NOT you");
    line += b;
    if (line == s_last) return;
    s_last = line;
    ++s_logs;
    LOG("[players] the player list: %d entr%s%s", n, n == 1 ? "y" : "ies", line.c_str());
}

bool StrandParts(void* player, std::uint32_t* parts) {
    const char* def = nullptr;
    bool in_hand = false;
    const char* slot = ToolEntity(player, 1, &def, &in_hand);
    if (!slot || !in_hand || !Read<std::uint8_t>(slot, 0x366)) return false;
    // The inventory placeholder can have three hidden children while the actual
    // hand model shows the coil. Read the same model that supplied held_weapon.
    const char* w = HeldEntity(player);
    if (!w) return false;
    std::uint32_t m = 0;
    int k = 0;
    for (const char* c = Read<const char*>(w, 0x88); c && k < 16; c = Read<const char*>(c, 0x90), ++k)
        if (Read<std::uint64_t>(c, 0x98) & 2) m |= 1u << k;
    static unsigned last = ~0u, count = 0;
    if (m != last && count < 60) {
        ++count;
        last = m;
        LOG("[strand] hand model %s, visible parts %X", w == slot ? "inventory" : "separate", m);
    }
    *parts = m;
    return k > 0;
}

namespace {
// The Strand's aim (DSStrandBehaviorComponent, derived from DSGunBehaviorComponent; docs/re/strand-animation.md): its
// vtable +0xE0 (0x1FEB120) starts aiming: +0x4D0 = 1, part [comp+0x6F8] shown alone, mode +0x708 = 2, and that part's
// DSSimpleAnimationComponent told to play (vf+0x68, 1): the moving rope. +0xE8 (0x1FEB200) ends it (the coil
// [comp+0x6F0] back, play 0). The copy's Strand only had its parts shown or hidden, so the aim part stood still
// (owner, 2026-12-19: "when aimed they get stiffed").
bool CallStrandAim(void* comp, bool aim) {
    using Fn = void(__fastcall*)(void*);
    __try {
        void* const* vt = *static_cast<void* const* const*>(comp);
        reinterpret_cast<Fn>(vt[(aim ? 0xE0 : 0xE8) / 8])(comp);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool g_strand_aim_ok = true;  // off after a fault

// The partner aims when their aim part (the child that is [comp+0x6F8]) is among the parts shown.
void SyncStrandAim(char* w, std::uint32_t parts) {
    static int s_logs = 0;
    if (!g_strand_aim_ok) return;
    void* comp = FindComponent(w, "DSStrandBehaviorComponent");
    if (!comp) {
        static const void* s_missing = nullptr;
        if (s_missing != w && s_logs < 20) {
            s_missing = w, ++s_logs;
            LOG("[strand] the copy's Strand %p has no DSStrandBehaviorComponent: %s", w, PartSignature(w).c_str());
        }
        return;
    }
    const char* aim_part = Read<const char*>(comp, 0x6F8);
    int k = 0, aim_index = -1;
    for (const char* c = Read<const char*>(w, 0x88); c && k < 16; c = Read<const char*>(c, 0x90), ++k)
        if (c == aim_part) aim_index = k;
    const bool aim = aim_index >= 0 && ((parts >> aim_index) & 1);
    if (aim == (Read<std::uint8_t>(comp, 0x4D0) != 0)) return;
    const bool ok = CallStrandAim(comp, aim);
    if (!ok) g_strand_aim_ok = false;
    if (s_logs < 40) {
        ++s_logs;
        LOG("[strand] the copy's Strand: aim %s (aim part is child %d, parts %X, mode %d)%s", aim ? "started" : "ended",
            aim_index, parts, Read<std::int32_t>(comp, 0x708), ok ? "" : ": FAULT, the aim is not followed this run");
    }
}
}  // namespace

void ApplyTools(void* body, std::uint32_t in_hand_mask, std::uint32_t which, std::uint16_t held_id,
                std::uint32_t strand_parts) {
    if (!body || !Get().equip_attach_helper) return;
    auto* lock = reinterpret_cast<CRITICAL_SECTION*>(static_cast<char*>(body) + 0x2A8);
    for (int i = 1; i <= 7; ++i) {
        if (!(which & (1u << (i - 1)))) continue;
        const bool want = (in_hand_mask & (1u << (i - 1))) != 0;
        const char* def = nullptr;
        bool in_hand = false;
        char* w = ToolEntity(body, i, &def, &in_hand);  // the body's own, if its inventory ever made one
        // 2c7c838: the body's own entry exists, so the tool made from the one in your hand never was. When you hold
        // a different weapon id than the body's own entry (the Strand you see is not entry 1), the body's own is put
        // away for good and the made one is used.
        const bool use_made = !w || St().tools[i] || (want && held_id && def && held_id != Read<std::uint16_t>(def, 0x20));
        if (w && use_made && Read<std::uint8_t>(w, 0x366)) {
            EnterCriticalSection(lock);
            w[0x366] = 0;
            LeaveCriticalSection(lock);
            SetEntityVisible(w, false);
        }
        if (use_made) w = MadeTool(body, i, want, want ? held_id : std::uint16_t{0}, &def, &in_hand);
        if (!w) continue;
        // Drawn needs the visible bit (+0x98 bit 1) too, as your own Strand has it (ToolsInHand): the body's own tool
        // entity was "in its hand, shown" in the logs but never seen (2026-12-11 tests) without it.
        const std::uint64_t wf = Read<std::uint64_t>(w, 0x98);
        const bool shown = Read<std::uint8_t>(w, 0x366) != 0 && (!want || ((wf & 2) && !(wf & 0x10000)));
        // The Strand's parts follow the partner's own (sent every frame), so they are checked even when the tool's
        // state did not change: aiming or stretching changes only the parts.
        const bool parts_follow = want && i == 1;
        if (want == shown && (!want || in_hand) && !parts_follow) {
            continue;
        }
        bool ok = true;
        EnterCriticalSection(lock);
        if (want && !in_hand) ok = CallAttach(w, def, 0x136, body, 0);
        if (ok) {
            w[0x366] = want ? 1 : 0;
            if (want) w[0x367] = 1;
        }
        LeaveCriticalSection(lock);
        if (ok) SetEntityVisible(w, want);
        // 2026-12-12 (b05d7d8): the body's Strand, "in its hand, shown", still unseen: its +0x98 differed from your held
        // Strand only in bit 16 (0x10000; 1B850093 vs 1A840093; bit 24 is set on every body entity). Your own Strand
        // has bit 16 set while put away (1A850090) and clear in your hand: the same is done on the body's.
        if (ok) {
            EnterCriticalSection(lock);
            auto* flags = reinterpret_cast<std::uint64_t*>(w + 0x98);
            *flags = want ? (*flags & ~std::uint64_t{0x10000}) : (*flags | 0x10000);
            LeaveCriticalSection(lock);
        }
        // 2026-12-13 18:22 (owner: "both pulled out strands, not visible yet"): with bit 16 cleared the body's Strand
        // still differed in its parts: your third part (the rope) has the visible bit (+0x98 bit 1: 1A844093), the
        // body's three had it clear (1B844091). Copying your parts only worked while you held your own (18:31: the
        // host, Strand put away, had all three clear and saw none): which parts show in the hand is learned from your
        // own tool while you hold it, and until then the third part only (as every in-hand log shows).
        // 2026-12-14 (the owner: the copy's Strand stretched when YOU right-clicked, and showed after it was put
        // away): the parts used to be learned from your own Strand, so the copy showed your aim or stretch part. Now
        // they are the partner's (the gear's Strand part bits); with an older partner build, the rope part only (as
        // every in-hand log shows). Put away: every part hidden too, so none stays behind.
        int parts_set = 0;
        if (ok) {
            // The other tools (boomerang, Dollman): as before, their parts as your own shows them while you hold it,
            // learned once (their parts were never reported wrong).
            static std::uint32_t s_learned[8] = {};
            if (i != 1 && want) {
                const char* mine_def = nullptr;
                bool mine_hand = false;
                const char* mine = ToolEntity(LocalPlayerEntity(), i, &mine_def, &mine_hand);
                if (mine && Read<std::uint8_t>(mine, 0x366) && !(Read<std::uint64_t>(mine, 0x98) & 0x10000)) {
                    std::uint32_t learned = 0;
                    int k = 0;
                    for (const char* mc = Read<const char*>(mine, 0x88); mc && k < 16; mc = Read<const char*>(mc, 0x90), ++k)
                        if (Read<std::uint64_t>(mc, 0x98) & 2) learned |= 1u << k;
                    if (learned) s_learned[i] = learned;
                }
            }
            const std::uint32_t parts = i != 1 ? (want ? s_learned[i] : 0u)
                                        : !want ? 0u : strand_parts != ~0u ? strand_parts : 1u << 2;
            // The Strand's own aim first (it shows its parts by itself); the loop below then matches the partner's.
            if (i == 1) SyncStrandAim(w, parts);
            int n = 0;
            for (char* bc = Read<char*>(w, 0x88); bc && n < 16; bc = Read<char*>(bc, 0x90), ++n) {
                const bool vis = (parts >> n) & 1;
                if (((Read<std::uint64_t>(bc, 0x98) & 2) != 0) == vis) continue;
                SetEntityVisible(bc, vis);
                ++parts_set;
            }
        }
        if (parts_follow && parts_set && g_tool_logs < 40)
            LOG("[strand] partner hand parts %X, updated %d children", strand_parts, parts_set);
        if (parts_follow && want == shown && in_hand) continue;  // only the parts changed: no state line
        if (g_tool_logs++ < 40)
            LOG("[weapons] the body's %s (%p): %s%s", kToolNames[i - 1], w, parts_set ? "(parts as the partner's) " : "",
                !ok ? "could not be put in its hand" : want ? "in its hand, shown" : "put away (hidden)");
        if (ok && want && g_tool_logs < 40) {
            ++g_tool_logs;
            const char* mine_def = nullptr;
            bool mine_hand = false;
            void* me = LocalPlayerEntity();
            const char* mine = ToolEntity(me, i, &mine_def, &mine_hand);
            LOG("[weapons]   the body's %s: %s", kToolNames[i - 1], ToolState(w, body).c_str());
            LOG("[weapons]   your %s:       %s", kToolNames[i - 1], ToolState(mine, me).c_str());
        }
    }
}

namespace {
std::string g_probe_logged;
unsigned long long g_probe_ms = 0;
}  // namespace

void ReadWeaponFlags(void* player, const void* const* records, std::uint8_t* flags, std::size_t count,
                     unsigned long long now) {
    // DSPlayerInventoryComponent [player+0x56D0]: weapon entries at +0xC0 + i * 0x40 (+0x20 the DSWeaponEntity,
    // +0x28 the baggage it stands for); entry 0 is never used, 1..7 are the built-in tools.
    const char* inv = Read<const char*>(player, 0x56D0);
    if (!inv) return;
    std::string line;
    const bool probe = now - g_probe_ms >= 2000;
    for (int i = 1; i < 0x60; ++i) {
        const char* entry = inv + 0xC0 + i * 0x40;
        const char* w = Read<const char*>(entry, 0x20);
        const void* b = Read<const void*>(entry, 0x28);
        if (!w || !b) continue;
        const char* def = Read<const char*>(w, 0x2180);
        std::uint8_t hand[16] = {}, helper[16] = {};
        ReadMemory(Read<const char*>(w, 0xC0) + 0xD0, hand, 16);
        if (def) ReadMemory(def + 0x136, helper, 16);
        static const std::uint8_t kZero[16] = {};
        const bool in_hand = def && std::memcmp(hand, helper, 16) == 0 && std::memcmp(helper, kZero, 16) != 0;
        const bool hidden = !(Read<std::uint64_t>(w, 0x98) & 2);
        std::uint8_t f = 0;
        if (in_hand) f |= net::kCargoInHand;
        if (hidden) f |= net::kCargoWeaponHidden;
        for (std::size_t k = 0; k < count; ++k)
            if (records[k] == b) flags[k] |= f;
        if (probe) {
            char buf[200];
            std::snprintf(buf, sizeof(buf), " [%d id %u key %08X slot %u%s%s shown %u/%u parent %s]", i,
                          Read<std::uint16_t>(def, 0x20), static_cast<std::uint32_t>(Read<std::uint64_t>(b, 0x18)),
                          Read<std::uint8_t>(Read<const void*>(b, 0x98), 0), in_hand ? " IN HAND" : "",
                          hidden ? " hidden" : "", Read<std::uint8_t>(w, 0x366), Read<std::uint8_t>(w, 0x367),
                          Read<const void*>(w, 0x80) ? ClassName(Read<const void*>(w, 0x80)) : "-");
            line += buf;
        }
    }
    if (!probe) return;
    g_probe_ms = now;
    if (line == g_probe_logged) return;
    g_probe_logged = line;
    LOG("[weapons] your guns:%s", line.empty() ? " none" : line.c_str());
}

}  // namespace ds2coop::game
