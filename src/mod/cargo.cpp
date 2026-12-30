#include "mod/abilities.hpp"
#include "mod/backpack.hpp"
#include "mod/cargo.hpp"
#include "mod/scanglow.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <vector>

#include <windows.h>

#include "mod/bodies_logic.hpp"
#include "mod/feed.hpp"
#include "mod/floor.hpp"
#include "mod/perks.hpp"
#include "mod/game.hpp"
#include "mod/weapons.hpp"
#include "mod/log.hpp"
#include "mod/session.hpp"

namespace ds2coop::game {

namespace {

template <class T>
T Read(const void* base, std::size_t off) {
    T v{};
    if (base) ReadMemory(static_cast<const char*>(base) + off, &v, sizeof(v));
    return v;
}

constexpr std::uint8_t kShoes = 14, kSpareShoes = 15;

// The item's maximum durabilities are whole numbers (u32: item +0x64 contents, +0x68 case; the game converts them
// with vcvtsi2ss); a record's +0x84 case / +0x88 contents are floats, the remaining durability (0..max).
float CaseMax(const void* item) { return static_cast<float>(Read<std::uint32_t>(item, 0x68)); }
float ContentsMax(const void* item) { return static_cast<float>(Read<std::uint32_t>(item, 0x64)); }

std::uint16_t Fraction(float value, float max) {
    if (!(max > 0) || !(value >= 0)) return 0;
    const double f = std::min(1.0, static_cast<double>(value) / max);
    return static_cast<std::uint16_t>(std::lround(f * 65535));
}

// spare_shoes: the spare boots (slot 15) are taken too. Only for what is sent: they hang on the left of the backpack,
// and a copy showed none (the owner, 2026-12-19: "boot hooks" not shown on the guest).
void AddNode(const char* node, int depth, net::Cargo* out, std::vector<const char*>* records = nullptr,
             bool spare_shoes = false, bool everything = false) {
    if (!node || depth > 4) return;
    const auto slots = Read<std::int32_t>(node, 0x28);
    const char* items = Read<const char*>(node, 0x30);
    for (std::int32_t i = 0; items && i < slots && i < 64; ++i) {
        const char* slot = items + std::size_t(i) * 0x1D0;
        const auto type = Read<std::uint8_t>(slot, 0);
        if (!everything && (type == kShoes || (type == kSpareShoes && !spare_shoes))) continue;
        // A slot the game hides (its hide requests, +0x40 count: the private room's suit hides the carrier slots): its
        // cargo is not on show, so it is not sent (the copies showed it in the room, 2026-12-10).
        if (!everything && Read<std::int32_t>(slot, 0x40) > 0) continue;
        const auto stacks = Read<std::int32_t>(slot, 0x10);
        const char* const* stack_list = Read<const char* const*>(slot, 0x18);
        for (std::int32_t s = 0; stack_list && s < stacks && s < 64; ++s) {
            const char* stack = Read<const char*>(stack_list, s * 8);
            const auto levels = Read<std::int32_t>(stack, 0x108);
            const char* const* bags = Read<const char* const*>(stack, 0x110);
            for (std::int32_t l = 0; bags && l < levels && l < 64; ++l) {
                const char* b = Read<const char*>(bags, l * 8);
                if (!b || (Read<std::uint32_t>(b, 0xE8) & 8)) continue;  // bit 3: deleted
                const char* item = Read<const char*>(b, 0x38);
                if (!item) continue;
                net::CargoPiece p;
                p.key = static_cast<std::uint32_t>(Read<std::uint64_t>(b, 0x18));
                p.name = Read<std::uint32_t>(item, 0x44);
                p.slot = type;
                p.stack = static_cast<std::uint8_t>(s);
                p.level = static_cast<std::uint8_t>(l);
                p.case_q = Fraction(Read<float>(b, 0x84), CaseMax(item));
                p.contents_q = Fraction(Read<float>(b, 0x88), ContentsMax(item));
                const float amount = Read<float>(b, 0x8C);
                p.amount = static_cast<std::uint16_t>(amount > 0 ? std::min(65535.0f, std::round(amount)) : 0);
                out->pieces.push_back(p);
                if (records) records->push_back(b);
            }
        }
    }
    const auto n = Read<std::int32_t>(node, 0x48);
    const char* const* children = Read<const char* const*>(node, 0x50);
    for (std::int32_t i = 0; children && i < n && i < 64; ++i)
        AddNode(Read<const char*>(children, i * 8), depth + 1, out, records, spare_shoes, everything);
}

// One line of a record's raw fields (to compare a real record with its display copy): floats +0x80..+0x9C, the
// pointers/handles the copy takes from it, flags, and its item's durability fields +0x58..+0x74.
// Cargo in the hands (slots 8 RightHand, 9 LeftHand) showed on the copy's back (the owner, 2026-12-19) though the copy
// put it in its hand slot ("no slot took it 0"). Once per piece (40 in all), yours and the copies': the piece's entity
// (record +0xF8 - 0x20), its parent and mover (+0x80, +0xC0) and where it is against the player.
void LogHeld(const char* who, const void* player, const std::vector<const char*>& records,
             const std::vector<net::CargoPiece>& pieces) {
    static std::vector<std::pair<const void*, std::uint32_t>> s_seen;
    for (std::size_t i = 0; i < records.size() && i < pieces.size(); ++i) {
        if ((pieces[i].slot != 8 && pieces[i].slot != 9) || s_seen.size() >= 40) continue;
        const char* rec = records[i];
        char* e = Read<char*>(rec, 0xF8);
        if (!e) continue;  // no entity yet: next time
        const std::pair<const void*, std::uint32_t> id{player, pieces[i].key};
        if (std::find(s_seen.begin(), s_seen.end(), id) != s_seen.end()) continue;
        s_seen.push_back(id);
        e -= 0x20;
        void* parent = Read<void*>(e, 0x80);
        void* mover = Read<void*>(e, 0xC0);
        WorldTransform pe{}, pp{};
        GetWorldTransform(e, &pe);
        GetWorldTransform(const_cast<void*>(player), &pp);
        const char* slot = Read<const char*>(rec, 0x98);
        LOG("[cargo] held %s: slot %u key %08X entity %p (%s), parent %p (%s), mover %p (%s), slot %p node %p; at %+.2f "
            "%+.2f %+.2f from the player",
            who, pieces[i].slot, pieces[i].key, e, ClassName(e), parent, parent ? ClassName(parent) : "-", mover,
            mover ? ClassName(mover) : "-", slot, Read<void*>(slot, 0x8), pe.pos[0] - pp.pos[0], pe.pos[1] - pp.pos[1],
            pe.pos[2] - pp.pos[2]);
    }
}

void LogRecord(const char* who, const char* b) {
    const char* item = Read<const char*>(b, 0x38);
    LOG("[cargo]   %s %p: +80 %04X %02X %02X | +84 %.3f +88 %.3f +8C %.3f | +90 %08X +B0 %08X | +C0 %p +C8 %p +D0 %p "
        "+D8 %04X | +E8 %08X +EC %08X +F0 %08X | +120 %p | entity %p",
        who, b, Read<std::uint16_t>(b, 0x80), Read<std::uint8_t>(b, 0x82), Read<std::uint8_t>(b, 0x83),
        Read<float>(b, 0x84), Read<float>(b, 0x88), Read<float>(b, 0x8C), Read<std::uint32_t>(b, 0x90),
        Read<std::uint32_t>(b, 0xB0), Read<void*>(b, 0xC0), Read<void*>(b, 0xC8), Read<void*>(b, 0xD0),
        Read<std::uint16_t>(b, 0xD8), Read<std::uint32_t>(b, 0xE8), Read<std::uint32_t>(b, 0xEC),
        Read<std::uint32_t>(b, 0xF0), Read<void*>(b, 0x120), Read<void*>(b, 0xF8));
    LOG("[cargo]     its item %p (name code %08X, case type %u): amount %u, +5C %u, weight %.2f, contents max %u, "
        "case max %u, initial contents %u, initial case %u, mission %u",
        item, Read<std::uint32_t>(item, 0x44), Read<std::uint8_t>(item, 0x49), Read<std::uint32_t>(item, 0x58),
        Read<std::uint32_t>(item, 0x5C), Read<float>(item, 0x60), Read<std::uint32_t>(item, 0x64),
        Read<std::uint32_t>(item, 0x68), Read<std::uint32_t>(item, 0x6C), Read<std::uint32_t>(item, 0x70),
        Read<std::uint32_t>(item, 0x74));
}

// ---- Display copies on the body ----
// Copy pool (manager): +0x24230 i32 free count, +0x24240 i32 live count, +0x24248 Baggage** live list, +0x24250 i32
// "no entities now" (the game's own passes), +0x36738 the manager's lock (its update holds it while it walks the live
// list). A copy: +0xE8 bit 1, own pool index +0xF4, slot +0x98, state +0x83 (2 once in a slot).
constexpr std::size_t kFree = 0x24230, kLiveCount = 0x24240, kLiveList = 0x24248, kNoEntities = 0x24250,
                      kLock = 0x36738;
constexpr std::int32_t kKeepFree = 32;  // copies left for the game's own uses (the private room's shelves)
constexpr std::uint8_t kBodyBag = 6, kCart = 8;  // case types never shown

struct Shown {
    void* copy;
    net::CargoPiece piece;
};
// Per body slot (the thread's body slot, game::CurrentBodySlot: puppet.cpp sets it around each body's work). One
// shared set would rebuild every frame with two bodies (each frame's ShowCargo would see "another body").
struct ShownSet {
    std::vector<Shown> shown;             // what is on the body now
    std::vector<net::CargoPiece> layout;  // the layout last built (or tried)
    std::vector<net::CargoPiece> real;    // the host's own pieces its player carries, as the newest message has them
    unsigned on_body = 0;  // how many of its host pieces were on the body then (floor::HostPieceSlot), and in which slots
    void* mgr = nullptr;
    void* body = nullptr;
    int show_logs = 0;
    int arrange_logs = 0;
    int glowing_logged = -1;
};
ShownSet g_sets[bodies::kSlots];
ShownSet& St() { return g_sets[CurrentBodySlot()]; }

void* Manager() {
    void* mgr = nullptr;
    if (Get().baggage_manager) ReadMemory(Get().baggage_manager, &mgr, 8);
    return mgr;
}

bool HaveDisplay() {
    const Addresses& a = Get();
    return a.baggage_manager && a.baggage_copy_create && a.baggage_copy_release && a.baggage_item_by_name &&
           a.baggage_lookup_c0 && a.baggage_lookup_c8 && a.baggage_volume && a.baggage_attach && a.baggage_detach;
}

bool SameLayout(const std::vector<net::CargoPiece>& a, const std::vector<net::CargoPiece>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (a[i].key != b[i].key || a[i].name != b[i].name || a[i].slot != b[i].slot || a[i].stack != b[i].stack ||
            a[i].level != b[i].level)
            return false;
    return true;
}

bool InLiveList(void* mgr, const void* copy) {
    const auto n = Read<std::int32_t>(mgr, kLiveCount);
    const void* const* list = Read<const void* const*>(mgr, kLiveList);
    for (std::int32_t i = 0; list && i < n && i < 0x10000; ++i)
        if (Read<const void*>(list, std::size_t(i) * 8) == copy) return true;
    return false;
}

// Each game call alone (no C++ objects with destructors next to __try). A fault: the game crashes and dumps.
using ItemByNameFn = void*(__fastcall*)(void*, std::uint32_t);
using FillFn = void(__fastcall*)(void*);
using VolumeFn = std::uint16_t(__fastcall*)(std::uint8_t);
using CopyCreateFn = void*(__fastcall*)(void*, const void*, const WorldTransform*, bool);
using CopyReleaseFn = void(__fastcall*)(void*, void*);
using AttachFn = void(__fastcall*)(void*, void*, std::uint8_t);
using DetachFn = void(__fastcall*)(void*, void*, std::uint8_t, const WorldTransform*);

void* CallItemByName(std::uint32_t name) {
    __try {
        return reinterpret_cast<ItemByNameFn>(Get().baggage_item_by_name)(nullptr, name);
    } __except (EXCEPTION_CONTINUE_SEARCH) {
        return nullptr;
    }
}

// Fills a fake source record (zeroed, in our memory) the way the game's own records look for this item.
void* CallMakeCopy(void* src, void* item, const WorldTransform* at) {
    __try {
        *reinterpret_cast<std::uint16_t*>(static_cast<char*>(src) + 0xD8) =
            reinterpret_cast<VolumeFn>(Get().baggage_volume)(*(static_cast<const std::uint8_t*>(item) + 0x4D));
        reinterpret_cast<FillFn>(Get().baggage_lookup_c0)(src);
        reinterpret_cast<FillFn>(Get().baggage_lookup_c8)(src);
        return reinterpret_cast<CopyCreateFn>(Get().baggage_copy_create)(nullptr, src, at, true);
    } __except (EXCEPTION_CONTINUE_SEARCH) {
        return nullptr;
    }
}

void CallAttach(void* node, void* copy, std::uint8_t slot) {
    __try {
        reinterpret_cast<AttachFn>(Get().baggage_attach)(node, copy, slot);
    } __except (EXCEPTION_CONTINUE_SEARCH) {
    }
}

// A whole slot's copies in one insert, in the given order (the partner's stack and level order): the slot is re-laid
// once from that list, as the partner's own game lays it from its records (the layout reads no position from a
// record, docs/re/floor-cargo.md). baggage_attach re-lays after each copy, which can pack them differently.
// False: an address is missing or the slot type is not on this node (the caller attaches one by one then).
bool CallAttachSlot(void* node, std::uint8_t type, const std::vector<void*>& copies) {
    const auto& a = Get();
    if (!a.baggage_find_slot || !a.baggage_list_get || !a.baggage_slot_insert || !a.baggage_list_free) return false;
    __try {
        void* slot = reinterpret_cast<void*(__fastcall*)(void*, std::uint8_t)>(a.baggage_find_slot)(node, type);
        if (!slot) return false;
        char* list = nullptr;
        reinterpret_cast<void(__fastcall*)(char**)>(a.baggage_list_get)(&list);
        if (!list) return false;
        auto* count = reinterpret_cast<std::int32_t*>(list + 0x12000);
        for (void* c : copies)
            if (*count < 0x12000 / 8) reinterpret_cast<void**>(list)[(*count)++] = c;
        reinterpret_cast<bool(__fastcall*)(void*, char*)>(a.baggage_slot_insert)(slot, list);
        reinterpret_cast<void(__fastcall*)(char**)>(a.baggage_list_free)(&list);
        return true;
    } __except (EXCEPTION_CONTINUE_SEARCH) {
    }
    return false;
}

// The backpack (slot type 1) as its player has it: the game's own insert sorts new pieces by size and adds later ones
// behind, whatever the order they come in. So the records are put into the slot's stacks the way the partner's are and
// the game lays the stacks out again, with nothing new to add (its own call after a piece is taken out, 0x118732B).
// The manager's lock is held; the records' and the slot's are taken here in the game's order (0x1185D50).
char* FindSlot(void* root, std::uint8_t type) {
    __try {
        return reinterpret_cast<char*(__fastcall*)(void*, std::uint8_t)>(Get().baggage_find_slot)(root, type);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

bool CallBackpackLayout(char* slot) {
    __try {
        char* list = nullptr;
        reinterpret_cast<void(__fastcall*)(char**)>(Get().baggage_list_get)(&list);
        if (!list) return false;
        *reinterpret_cast<std::int32_t*>(list + 0x12000) = 0;
        const bool ok = reinterpret_cast<bool(__fastcall*)(char*, char*)>(Get().baggage_backpack_layout)(slot, list);
        reinterpret_cast<void(__fastcall*)(char**)>(Get().baggage_list_free)(&list);
        return ok;
    } __except (EXCEPTION_CONTINUE_SEARCH) {  // inside the engine: let the game crash and dump
    }
    return false;
}

// stack_of / level_of: where the partner has a record of this slot, false if it is not in their cargo (those keep
// their stacks, behind the partner's). Null when the stacks are the partner's now, else why not (nothing changed).
template <class Where>
const char* ArrangeBackpack(void* root, Where where) {
    constexpr std::size_t kCount = 0x108, kArray = 0x110, kSize = 0x118;  // of a stack; +0x10C the array's capacity
    const auto& a = Get();
    if (!a.baggage_find_slot || !a.baggage_list_get || !a.baggage_list_free || !a.baggage_backpack_layout)
        return "an address is missing";
    char* slot = FindSlot(root, 1);
    const auto kind = Read<std::uint8_t>(Read<void*>(slot, 8), 0x10);
    if (!slot || Read<std::uint8_t>(slot, 0) != 1 || (kind != 1 && kind != 0x13)) return "no backpack slot";
    struct Rec { char* record; void* shape; int stack, level; };
    const auto stacks = Read<std::int32_t>(slot, 0x10);
    char* const* list = Read<char* const*>(slot, 0x18);
    if (!list || stacks <= 0 || stacks > 64) return "the slot is empty";
    std::vector<Rec> recs;
    bool same = true;
    for (int i = 0; i < stacks; ++i) {
        const auto n = Read<std::int32_t>(list[i], kCount);
        char* const* in = Read<char* const*>(list[i], kArray);
        if (!in || n <= 0 || n > 64) return "a stack could not be read";
        for (int l = 0; l < n; ++l) {
            Rec r{in[l], Read<void*>(list[i], 8), 1000 + i, l};
            where(r.record, &r.stack, &r.level);
            same &= r.stack == i && r.level == l;
            recs.push_back(r);
        }
    }
    if (same) return nullptr;
    std::stable_sort(recs.begin(), recs.end(),
                     [](const Rec& x, const Rec& y) { return x.stack != y.stack ? x.stack < y.stack : x.level < y.level; });
    std::vector<std::vector<Rec>> want;
    for (const Rec& r : recs) {
        if (want.empty() || want.back().back().stack != r.stack) want.emplace_back();
        want.back().push_back(r);
    }
    if (want.size() > static_cast<std::size_t>(stacks)) return "the partner has more stacks than the game made here";
    // The arrays are the engine's: the one with the most room goes to the tallest stack.
    struct Array { std::int32_t count, capacity; char** data; };
    static_assert(sizeof(Array) == 16);
    std::vector<Array> arrays;
    for (int i = 0; i < stacks; ++i) arrays.push_back(Read<Array>(list[i], kCount));
    std::sort(arrays.begin(), arrays.end(), [](const Array& x, const Array& y) { return x.capacity > y.capacity; });
    std::vector<std::size_t> order(want.size());
    for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](std::size_t x, std::size_t y) { return want[x].size() > want[y].size(); });
    for (std::size_t i = 0; i < order.size(); ++i)
        if (want[order[i]].size() > static_cast<std::size_t>(std::max(arrays[i].capacity, 0))) return "a stack has no room";
    for (const Rec& r : recs) EnterCriticalSection(reinterpret_cast<CRITICAL_SECTION*>(r.record + 0x138));
    auto* lock = reinterpret_cast<PSRWLOCK>(slot + 0x1C0);
    AcquireSRWLockExclusive(lock);
    for (std::size_t i = 0; i < static_cast<std::size_t>(stacks); ++i) {
        // Stack order[i] takes array i; the stacks the partner does not have stay empty (the layout drops them).
        const std::size_t at = i < order.size() ? order[i] : i;
        Array arr = arrays[i];
        arr.count = 0;
        std::uint16_t size = 0;
        if (i < order.size()) {
            for (const Rec& r : want[at]) {
                arr.data[arr.count++] = r.record;
                size = static_cast<std::uint16_t>(size + Read<std::uint16_t>(r.record, 0xD8));
            }
            std::memcpy(list[at] + 8, &want[at].front().shape, sizeof(void*));
        }
        std::memcpy(list[at] + kCount, &arr, sizeof(arr));
        std::memcpy(list[at] + kSize, &size, sizeof(size));
    }
    const bool ok = CallBackpackLayout(slot);
    ReleaseSRWLockExclusive(lock);
    for (const Rec& r : recs) LeaveCriticalSection(reinterpret_cast<CRITICAL_SECTION*>(r.record + 0x138));
    return ok ? nullptr : "the game refused the layout";
}

void CallMakeEntity(void* copy) {
    __try {
        reinterpret_cast<FillFn>(Get().baggage_make_entity)(copy);
    } __except (EXCEPTION_CONTINUE_SEARCH) {
    }
}

// Detached from its slot (if in one; no world transform: no drop message), then back to the pool. Only for a copy in
// the live list: the release takes it out of that list by searching it, and a copy not there would wreck it.
void CallRelease(void* mgr, void* copy) {
    __try {
        void* slot = *reinterpret_cast<void**>(static_cast<char*>(copy) + 0x98);
        if (slot) reinterpret_cast<DetachFn>(Get().baggage_detach)(slot, copy, 1, nullptr);
        reinterpret_cast<CopyReleaseFn>(Get().baggage_copy_release)(mgr, copy);
    } __except (EXCEPTION_CONTINUE_SEARCH) {
    }
}

// The delivery glow on the copies (docs/re/delivery-glow.md): the game's own "start outline: NearDestination"
// MsgDsBaggageEvent (built as at 0x11C8EBB), sent to each glowing copy's entity every frame, as the game does for
// the real pieces in its delivery area. The outline component keeps the glow while it comes and fades it when it stops.
constexpr std::uint32_t kOutlineStart = 0x4C87C18F;
constexpr std::uint32_t kNearDestination = 0xE;
using SendMsgFn = void(__fastcall*)(void* entity, void* msg, int mode);
using MsgReleaseFn = void(__fastcall*)(void* part);

bool HaveGlow() {
    const Addresses& a = Get();
    return a.glow_msg_vtable && a.glow_msg_scale && a.glow_msg_block && a.entity_send_msg && a.msg_release;
}

int SendGlowMessage(void* const* entities, int n) {
    alignas(16) char m[0xB0] = {};
    *reinterpret_cast<void**>(m) = Get().glow_msg_vtable;
    *reinterpret_cast<std::uint32_t*>(m + 0x10) = kOutlineStart;
    if (!ReadMemory(Get().glow_msg_block, m + 0x30, 32) || !ReadMemory(Get().glow_msg_scale, m + 0x50, 4)) return 0;
    *reinterpret_cast<void**>(m + 0x88) = m + 0x70;
    *reinterpret_cast<std::uint32_t*>(m + 0x98) = kNearDestination;
    int sent = 0;
    __try {
        for (int i = 0; i < n; ++i) {
            m[8] = 0;  // the handled flag, cleared before every send as the game does
            reinterpret_cast<SendMsgFn>(Get().entity_send_msg)(entities[i], m, 0);
            ++sent;
        }
        reinterpret_cast<MsgReleaseFn>(Get().msg_release)(m + 0x70);
    } __except (EXCEPTION_CONTINUE_SEARCH) {
    }
    return sent;
}

// Under the manager's lock (the game's order: manager lock, then each entity's own lock inside the send), so no copy
// is released or recycled while its entity is used; only copies still in the pool's live list.
void SendGlows(void* mgr) {
    if (!HaveGlow()) return;
    bool any = false;
    for (const Shown& s : St().shown) any |= (s.piece.flags & net::kCargoGlow) != 0;
    int n = 0;
    if (any) {
        auto* lock = reinterpret_cast<PSRWLOCK>(static_cast<char*>(mgr) + kLock);
        if (!TryAcquireSRWLockExclusive(lock)) return;  // its update is walking the copies: next frame
        void* entities[64];
        for (const Shown& s : St().shown) {
            if (!(s.piece.flags & net::kCargoGlow) || n >= 64 || !InLiveList(mgr, s.copy) || !Read<void*>(s.copy, 0x38))
                continue;
            char* e = Read<char*>(s.copy, 0xF8);
            if (e) entities[n++] = e - 0x20;
        }
        if (n) SendGlowMessage(entities, n);
        ReleaseSRWLockExclusive(lock);
        if (abilities::AnyMending(GetTickCount64()))
            for (int i = 0; i < n; ++i) scanglow::Whiten(entities[i]);
    }
    if (n != St().glowing_logged) {
        St().glowing_logged = n;
        LOG("[cargo] delivery glow on the copy: %d piece(s)", n);
    }
}

// Under the manager's lock. body_alive false: the body's slots are gone, so no detach (the slot link is cleared).
void ReleaseAllLocked(void* mgr, bool body_alive) {
    int left = 0;
    for (const Shown& s : St().shown) {
        if (!InLiveList(mgr, s.copy)) {
            ++left;
            continue;
        }
        if (!body_alive) *reinterpret_cast<void**>(static_cast<char*>(s.copy) + 0x98) = nullptr;
        CallRelease(mgr, s.copy);
    }
    if (left) LOG("[cargo] %d shown piece(s) were no longer in the copy pool's list: left alone", left);
    St().shown.clear();
}

void PutValues(char* b, const net::CargoPiece& p, const void* item) {
    *reinterpret_cast<float*>(b + 0x84) = p.case_q / 65535.0f * CaseMax(item);
    *reinterpret_cast<float*>(b + 0x88) = p.contents_q / 65535.0f * ContentsMax(item);
    *reinterpret_cast<float*>(b + 0x8C) = static_cast<float>(p.amount);
}

// Issue #28: the display copies are records of this world, so this game's repair spray can mend them. A copy whose
// case is now clearly above what its owner sent was mended here: the owner is told (net/repair.hpp) and the copy's
// piece takes the new level (the owner's next cargo message, mended or not, then rules again). Lock held.
void NoteRepairsLocked(int owner) {
    net::Repair rp;
    rp.target = static_cast<std::uint8_t>(owner);
    for (Shown& s : St().shown) {
        const void* item = Read<void*>(s.copy, 0x38);
        const float max = item ? CaseMax(item) : 0.0f;
        if (max <= 0.0f) continue;
        const float now = Read<float>(s.copy, 0x84), sent = s.piece.case_q / 65535.0f * max;
        if (!net::ReportRepair(sent, now, max) || rp.pieces.size() >= net::kRepairMax) continue;
        const std::uint16_t q = Fraction(now, max);
        LOG("[cargo] your spray mended player %d's piece %08X on their copy: case %.0f%% -> %.0f%% (sent to them)",
            owner + 1, s.piece.key, s.piece.case_q * 100.0 / 65535, q * 100.0 / 65535);
        rp.pieces.push_back({s.piece.key, q});
        s.piece.case_q = q;
    }
    if (!rp.pieces.empty()) session::QueueRepair(rp);
}

}  // namespace

// The pieces Rainy's Corefall mended last (their ids) and until when they glow. Game thread.
std::vector<std::uint64_t> g_mended;
unsigned long long g_mended_until = 0;

int ApplyCorefall(void* player) {
    if (!player || InPartnerScope()) return 0;
    const auto* ws = Read<const char*>(Get().menu_work_global, 0);
    std::uint8_t inMenu{};
    if (!ws || !ReadMemory(ws + 0xC7250, &inMenu, sizeof(inMenu)) || inMenu) return 0;
    void* mgr = Manager();
    if (!mgr || !Read<void*>(mgr, 0x10)) return 0;
    auto* lock = reinterpret_cast<PSRWLOCK>(static_cast<char*>(mgr) + kLock);
    if (!TryAcquireSRWLockExclusive(lock)) return 0;
    struct Unlock {
        PSRWLOCK held;
        ~Unlock() { ReleaseSRWLockExclusive(held); }
    } unlock{lock};
    const auto* root = Read<const char*>(Read<void*>(player, 0x56D8), 0x50);
    if (!root || root != Read<const char*>(mgr, 0x24288)) return 0;
    std::vector<const char*> records;
    CarriedRecords(player, &records);
    std::sort(records.begin(), records.end(), std::less<>{});
    records.erase(std::unique(records.begin(), records.end()), records.end());
    int changed = 0;
    std::vector<std::uint64_t> mended;
    for (const char* b : records) {
        const auto id = Read<std::uint64_t>(b, 0x18);
        const auto state = Read<std::uint8_t>(b, 0x83);
        if (!id || id == UINT64_MAX || state == 0 || state == 3 || !Read<void*>(b, 0x98)) continue;
        const auto maximum = Read<std::uint32_t>(Read<void*>(b, 0x38), 0x68);
        const float was = Read<float>(b, 0x84);
        const float next = perks::Mend(was, maximum);
        if (next > was && WriteMemory(const_cast<char*>(b) + 0x84, &next, sizeof(next))) ++changed, mended.push_back(id);
    }
    if (changed) g_mended = std::move(mended), g_mended_until = GetTickCount64() + 1500;
    return changed;
}

void GlowMended(void* player, unsigned long long now) {
    static int s_logged = -1;
    int n = 0, white = 0;
    void* mgr = now < g_mended_until && player && HaveGlow() ? Manager() : nullptr;
    if (mgr) {
        auto* lock = reinterpret_cast<PSRWLOCK>(static_cast<char*>(mgr) + kLock);
        if (!TryAcquireSRWLockExclusive(lock)) return;  // its update is walking them: next frame
        std::vector<const char*> records;
        CarriedRecords(player, &records);
        void* entities[64];
        for (const char* b : records) {
            if (n >= 64 || std::find(g_mended.begin(), g_mended.end(), Read<std::uint64_t>(b, 0x18)) == g_mended.end()) continue;
            if (char* e = Read<char*>(b, 0xF8)) entities[n++] = e - 0x20;
        }
        if (n) n = SendGlowMessage(entities, n);
        ReleaseSRWLockExclusive(lock);
        for (int i = 0; i < n; ++i) white += scanglow::Whiten(entities[i]);
    }
    if (n * 100 + white != s_logged) {
        s_logged = n * 100 + white;
        LOG("[perks] Corefall glow on %d carried case(s), %d white", n, white);
    }
}

void ApplyRepairs(void* player, const std::vector<net::Repair>& repairs) {
    if (repairs.empty() || !player) return;
    std::vector<const char*> records;
    CarriedRecords(player, &records);
    std::vector<std::uint32_t> keys;
    keys.reserve(records.size());
    for (const char* b : records) {
        const auto local = Read<std::uint64_t>(b, 0x18);
        std::uint64_t host = 0;
        const bool mirror = floor::MirrorHostId(local, &host);
        keys.push_back(net::CarriedKey(local, mirror, host));
    }
    for (const net::Repair& rp : repairs)
        for (const net::RepairPiece& p : rp.pieces) {
            const auto match = net::RepairTarget(keys, p.key);
            if (match == records.size()) {
                LOG("[cargo] repair skipped for %08X: no unique carried key", p.key);
                continue;
            }
            const char* b = records[match];
            const void* item = Read<void*>(b, 0x38);
            const float max = item ? CaseMax(item) : 0.0f, was = Read<float>(b, 0x84);
            const float want = p.case_q / 65535.0f * max;
            if (max > 0.0f && want > was) *reinterpret_cast<float*>(const_cast<char*>(b) + 0x84) = std::min(want, max);
            const float now = max > 0.0f ? std::max(was, std::min(want, max)) : was;
            LOG("[cargo] another player's spray mended your piece %08X: case %.0f%% -> %.0f%%", p.key,
                max > 0.0f ? was * 100.0 / max : 0.0, max > 0.0f ? now * 100.0 / max : 0.0);
            // Issue #76: the owner hears it once, when the piece is whole again (each repair step is ~0.5 s of
            // spray, so a line per step would flood the feed).
            if (net::RepairReachesFull(was, now, max)) {
                const std::string who = rp.from >= 0 ? session::DisplayName(rp.from) : std::string("Another player");
                feed::Post("%s fully restored the container of your cargo", who.c_str());
                LOG("[cargo] piece %08X fully restored by %s: feed line posted", p.key, who.c_str());
            }
        }
}

void ShowCargo(void* body, const net::Cargo& cargo, int owner) {
    if (!HaveDisplay()) return;
    void* mgr = Manager();
    if (!St().shown.empty() && (mgr != St().mgr || body != St().body)) {
        if (mgr != St().mgr) {  // a reload replaced the manager (and its pool): nothing of ours is left in it
            LOG("[cargo] the baggage manager was replaced: %zu shown piece(s) forgotten", St().shown.size());
            St().shown.clear();
        } else {
            ForgetShownCargo(false);
        }
        St().layout.clear();
    }
    void* root = Read<void*>(Read<void*>(body, 0x56D8), 0x50);
    if (!body || !mgr || !Read<void*>(mgr, 0x10) || !root) return;
    St().mgr = mgr, St().body = body;
    // The host's own records on the body change what needs a copy: rebuilt when that count changes (a copy made
    // while the record was not there yet would stay beside it: doubled).
    unsigned on_body_now = 0;
    St().real.clear();
    for (const net::CargoPiece& p : cargo.pieces)
        if (p.flags & net::kCargoHostPiece) St().real.push_back(p);
    for (const net::CargoPiece& p : cargo.pieces)
        if (const int s = p.flags & net::kCargoHostPiece ? floor::HostPieceSlot(p.key) : -1; s >= 0)
            on_body_now = on_body_now * 31 + s + 1;
    if (SameLayout(cargo.pieces, St().layout) && on_body_now == St().on_body) {  // same pieces in the same places: the condition and amount, in place
        SendGlows(mgr);
        if (owner >= 0 && !St().shown.empty()) {
            auto* rl = reinterpret_cast<PSRWLOCK>(static_cast<char*>(mgr) + kLock);
            if (TryAcquireSRWLockExclusive(rl)) {
                NoteRepairsLocked(owner);
                ReleaseSRWLockExclusive(rl);
            }
        }
        bool changed = false;
        for (const Shown& s : St().shown)
            for (const net::CargoPiece& p : cargo.pieces) changed |= p.key == s.piece.key && !(p == s.piece);
        if (!changed) return;
        auto* lock = reinterpret_cast<PSRWLOCK>(static_cast<char*>(mgr) + kLock);
        if (!TryAcquireSRWLockExclusive(lock)) return;  // its update is walking the copies: next frame
        for (Shown& s : St().shown) {
            for (const net::CargoPiece& p : cargo.pieces) {
                if (p.key != s.piece.key || p == s.piece) continue;
                PutValues(static_cast<char*>(s.copy), p, Read<void*>(s.copy, 0x38));
                s.piece = p;
            }
        }
        ReleaseSRWLockExclusive(lock);
        return;
    }
    auto* lock = reinterpret_cast<PSRWLOCK>(static_cast<char*>(mgr) + kLock);
    if (!TryAcquireSRWLockExclusive(lock)) return;  // its update is walking the copies: next frame
    ReleaseAllLocked(mgr, true);
    WorldTransform at{};
    GetWorldTransform(body, &at);
    int unknown = 0, never = 0, no_copy = 0, no_slot = 0, on_body = 0;
    // Entities are made after the manager lock is let go: making one can wait on that same lock (the 23:47 host freeze
    // was this call on a real record, floor.cpp MakeLater; HANDOFF Q3).
    std::vector<void*> make;
    std::vector<std::pair<void*, net::CargoPiece>> made;  // copies made, not in a slot yet
    for (const net::CargoPiece& p : cargo.pieces) {
        void* item = CallItemByName(p.name);
        if (!item) {
            ++unknown;
            continue;
        }
        const auto case_type = Read<std::uint8_t>(item, 0x49);
        if (case_type == kBodyBag || case_type == kCart) {
            ++never;
            continue;
        }
        // The host's own record of this piece is on the body (real cargo on the body, stage 1): no copy, but for one in a hand
        // (floor.cpp HostBodies: the real one is unseen on the back meanwhile).
        if ((p.flags & net::kCargoHostPiece) && !net::HandSlot(p.slot) && floor::HostPieceSlot(p.key) >= 0) {
            ++on_body;
            continue;
        }
        if (Read<std::int32_t>(mgr, kFree) <= kKeepFree) {
            ++no_copy;
            continue;
        }
        alignas(16) char src[0x160] = {};
        *reinterpret_cast<std::uint64_t*>(src + 0x18) = ~0ull;  // no id: find-by-id never returns it
        *reinterpret_cast<std::uint64_t*>(src + 0x20) = ~0ull;
        *reinterpret_cast<void**>(src + 0x38) = item;
        *reinterpret_cast<std::uint16_t*>(src + 0x80) = 0xFFFF;
        src[0x83] = 1;  // the slot insert drops records in state 0 or 3
        PutValues(src, p, item);
        void* copy = CallMakeCopy(src, item, &at);
        if (!copy) {
            ++no_copy;
            continue;
        }
        made.push_back({copy, p});
    }
    // Into their slots: each slot's copies in one insert, in the partner's order (pieces come slot, stack, level).
    int batched = 0;
    for (std::size_t i = 0; i < made.size();) {
        std::size_t j = i;
        std::vector<void*> group;
        for (; j < made.size() && made[j].second.slot == made[i].second.slot; ++j) group.push_back(made[j].first);
        if (CallAttachSlot(root, made[i].second.slot, group)) ++batched;
        else
            for (void* c : group) CallAttach(root, c, made[i].second.slot);
        i = j;
    }
    for (const auto& [copy, p] : made) {
        // The insert can report success without taking it (catch-all slots): in a slot only if it says so.
        if (!Read<void*>(copy, 0x98) || Read<std::uint8_t>(copy, 0x83) != 2) {
            ++no_slot;
            if (InLiveList(mgr, copy)) CallRelease(mgr, copy);
            continue;
        }
        if (Get().baggage_make_entity && Read<std::int32_t>(mgr, kNoEntities) == 0) make.push_back(copy);
        St().shown.push_back({copy, p});
    }
    // Then the backpack's stacks as the partner has them, the host's own records on the body included.
    const auto theirs = [&](const void* record) -> const net::CargoPiece* {
        for (const Shown& s : St().shown)
            if (s.copy == record) return &s.piece;
        const auto key = static_cast<std::uint32_t>(Read<std::uint64_t>(record, 0x18));
        for (const net::CargoPiece& p : cargo.pieces)
            if ((p.flags & net::kCargoHostPiece) && p.key == key) return &p;
        return nullptr;
    };
    const char* why = ArrangeBackpack(root, [&](const void* record, int* stack, int* level) {
        if (const net::CargoPiece* p = theirs(record); p && p->slot == 1) *stack = p->stack, *level = p->level;
    });
    {
        net::Cargo laid;
        std::vector<const char*> records;
        AddNode(static_cast<const char*>(root), 0, &laid, &records);
        int same = 0, moved = 0;
        std::string diff;
        for (std::size_t i = 0; i < records.size(); ++i) {
            const net::CargoPiece* p = theirs(records[i]);
            if (!p) continue;
            const net::CargoPiece& now = laid.pieces[i];
            if (now.slot == p->slot && now.stack == p->stack && now.level == p->level) {
                ++same;
            } else if (++moved <= 8) {
                char b[64];
                snprintf(b, sizeof(b), " [%08X %u:%u/%u, theirs %u:%u/%u]", p->key, now.slot, now.stack, now.level, p->slot,
                         p->stack, p->level);
                diff += b;
            }
        }
        if (same + moved && St().arrange_logs < (moved || why ? 60 : 20)) {
            ++St().arrange_logs;
            LOG("[cargo] arrangement on body %d: %d piece(s) where the partner has them, %d elsewhere (slot:stack/level; "
                "%d slot(s) inserted whole; backpack %s)%s", CurrentBodySlot(), same, moved, batched,
                why ? why : "laid out as theirs", diff.c_str());
        }
    }
    ReleaseSRWLockExclusive(lock);
    for (void* copy : make)  // still in its slot (nothing ran between: this is the game thread)
        if (Read<void*>(copy, 0x98) && Read<std::uint8_t>(copy, 0x83) == 2) CallMakeEntity(copy);
    {
        std::vector<const char*> recs;
        std::vector<net::CargoPiece> ps;
        for (const Shown& s : St().shown) recs.push_back(static_cast<const char*>(s.copy)), ps.push_back(s.piece);
        LogHeld("copy", body, recs, ps);
    }
    St().layout = cargo.pieces;
    St().on_body = on_body_now;
    if (St().show_logs < 10)
        for (const Shown& s : St().shown) LogRecord("copy", static_cast<const char*>(s.copy));
    if (St().show_logs < 30) {
        ++St().show_logs;
        LOG("[cargo] on body %d: %zu of %zu piece(s) (unknown %d, never shown %d, no free copy %d, no slot took it "
            "%d, your own piece on the body %d; %d copies free)", CurrentBodySlot(), St().shown.size(),
            cargo.pieces.size(), unknown, never, no_copy, no_slot, on_body, Read<std::int32_t>(mgr, kFree));
    }
}

void ShownPieces(std::vector<std::pair<void*, net::CargoPiece>>* out) {
    out->clear();
    for (const Shown& s : St().shown) out->emplace_back(s.copy, s.piece);
    for (const net::CargoPiece& p : St().real)
        if (void* b = floor::HostPieceOnBody(p.key)) out->emplace_back(b, p);
}

void ForgetShownCargo(bool body_alive) {
    St().layout.clear(), St().real.clear();
    if (St().shown.empty()) return;
    void* mgr = Manager();
    if (!mgr || mgr != St().mgr) {
        LOG("[cargo] the baggage manager was replaced: %zu shown piece(s) forgotten", St().shown.size());
        St().shown.clear();
        return;
    }
    // Blocking: this must happen before the body goes. The frame tick never holds this lock, so no deadlock.
    auto* lock = reinterpret_cast<PSRWLOCK>(static_cast<char*>(mgr) + kLock);
    AcquireSRWLockExclusive(lock);
    const std::size_t n = St().shown.size();
    ReleaseAllLocked(mgr, body_alive);
    ReleaseSRWLockExclusive(lock);
    LOG("[cargo] %zu shown piece(s) taken off the body%s", n, body_alive ? "" : " (the game had removed it)");
}

bool ReadCarried(void* player, net::Cargo* out) {
    out->pieces.clear();
    const char* comp = Read<const char*>(player, 0x56D8);
    const char* root = Read<const char*>(comp, 0x50);
    if (!root) return false;
    std::vector<const char*> records;
    AddNode(root, 0, out, &records, true);
    if (const void* node = DetachedBackpackNode(player))  // taken off: its cargo still shows in it, on the copies too (#53)
        AddNode(static_cast<const char*>(node), 1, out, &records, true);
    LogHeld("yours", player, records, out->pieces);
    // Glowing: in the baggage manager's NearDestination list (+0xE0 count, +0xE8 records), rebuilt by the game when
    // the player enters or leaves a delivery area.
    if (const char* mgr = static_cast<const char*>(Manager())) {
        const auto n = Read<std::int32_t>(mgr, 0xE0);
        const char* const* list = Read<const char* const*>(mgr, 0xE8);
        for (std::int32_t k = 0; list && k < n && k < 256; ++k) {
            const char* b = Read<const char*>(list, k * 8);
            for (std::size_t i = 0; i < records.size(); ++i)
                if (records[i] == b) out->pieces[i].flags |= net::kCargoGlow;
        }
    }
    if (GetTickCount64() < g_mended_until)  // Rainy's Corefall is mending them
        for (std::size_t i = 0; i < records.size(); ++i)
            if (std::find(g_mended.begin(), g_mended.end(), Read<std::uint64_t>(records[i], 0x18)) != g_mended.end())
                out->pieces[i].flags |= net::kCargoGlow;
    // Guns: in the hand, or hidden (from the player's inventory weapon entries).
    std::vector<std::uint8_t> flags(records.size(), 0);
    ReadWeaponFlags(player, reinterpret_cast<const void* const*>(records.data()), flags.data(), records.size(),
                    GetTickCount64());
    for (std::size_t i = 0; i < records.size(); ++i) out->pieces[i].flags |= flags[i];
    // Your copies of the host's floor pieces: sent under the host's id, so the host's game puts its own record on
    // your body (real cargo on the body, stage 1).
    for (std::size_t i = 0; i < records.size(); ++i) {
        std::uint64_t host = 0;
        const auto local = Read<std::uint64_t>(records[i], 0x18);
        const bool mirror = floor::MirrorHostId(local, &host);
        out->pieces[i].key = net::CarriedKey(local, mirror, host);
        if (mirror) out->pieces[i].flags |= net::kCargoHostPiece;
    }
    return true;
}

void HeldEntities(void* player, bool copies_only, std::vector<std::pair<std::uint8_t, void*>>* out) {
    out->clear();
    net::Cargo pieces;
    std::vector<const char*> records;
    AddNode(Read<const char*>(Read<const char*>(player, 0x56D8), 0x50), 0, &pieces, &records);
    for (std::size_t i = 0; i < records.size() && i < pieces.pieces.size(); ++i) {
        const std::uint8_t slot = pieces.pieces[i].slot;
        char* e = slot == 8 || slot == 9 ? Read<char*>(records[i], 0xF8) : nullptr;
        if (e && (!copies_only || (Read<std::uint32_t>(records[i], 0xE8) & 2))) out->emplace_back(slot, e - 0x20);
    }
}

void CarriedRecords(void* player, std::vector<const char*>* out) {
    out->clear();
    net::Cargo unused;
    AddNode(Read<const char*>(Read<const char*>(player, 0x56D8), 0x50), 0, &unused, out);
}

bool AllCarried(void* player, net::Cargo* pieces, std::vector<const char*>* records) {
    const char* root = Read<const char*>(Read<const char*>(player, 0x56D8), 0x50);
    if (!root) return false;
    AddNode(root, 0, pieces, records, true, true);
    return true;
}

void LogCarriedRecords(void* player) {
    const char* root = Read<const char*>(Read<const char*>(player, 0x56D8), 0x50);
    net::Cargo unused;
    std::vector<const char*> records;
    AddNode(root, 0, &unused, &records);
    for (const char* b : records) LogRecord("yours", b);
}

void LogCargo(const char* who, const net::Cargo& cargo) {
    LOG("[cargo] %s carries %zu piece(s)", who, cargo.pieces.size());
    for (const net::CargoPiece& p : cargo.pieces)
        LOG("[cargo]   slot %u stack %u level %u: name code %08X, case %.0f%%, contents %.0f%%, amount %u (key %08X)",
            p.slot, p.stack, p.level, p.name, p.case_q * 100.0 / 65535, p.contents_q * 100.0 / 65535, p.amount, p.key);
}

}  // namespace ds2coop::game
