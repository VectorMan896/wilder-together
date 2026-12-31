#include "mod/baggage.hpp"

#include <windows.h>

#include <intrin.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <string>

#include "mod/bodies_logic.hpp"
#include "mod/floor.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/selfcheck.hpp"
#include "mod/trace.hpp"

namespace ds2coop::game {

namespace {

// Node: +0x10 u8 kind, +0x20 u32 id, +0x28 i32 item count (+0x30 items, 0x1D0 each), +0x38 u32 parent id,
// +0x40 parent node, +0x48 i32 child count, +0x50 children. Manager: +0x24278 i32 count, +0x24280 registered nodes.
constexpr std::ptrdiff_t kCount = 0x24278, kList = 0x24280;

template <typename T>
T Field(const void* base, std::ptrdiff_t off) {
    T v{};
    if (base) ReadMemory(static_cast<const char*>(base) + off, &v, sizeof(v));
    return v;
}

std::vector<void*> Children(const void* node) {
    std::vector<void*> out;
    const auto n = Field<std::int32_t>(node, 0x48);
    const auto* list = Field<void* const*>(node, 0x50);
    if (!list || n <= 0 || n > 256) return out;
    for (std::int32_t i = 0; i < n; ++i) out.push_back(Field<void*>(list, i * 8));
    return out;
}

bool Ours(const std::vector<void*>& ours, const void* node) {
    return std::find(ours.begin(), ours.end(), node) != ours.end();
}

using SetParentFn = void(__fastcall*)(void* node, void* parent);

bool CallSetParent(void* fn, void* node) {
    __try {
        reinterpret_cast<SetParentFn>(fn)(node, nullptr);
        return true;
    } __except (EXCEPTION_CONTINUE_SEARCH) {  // inside the engine with its locks: let the game crash and dump
        return false;
    }
}

using RegisterFn = void(__fastcall*)(void* self, void* node);
RegisterFn g_register = nullptr;
constexpr std::uint32_t kPartnerIdBit = bodies::kBodyIdBit;  // any body's node (the carrier search keys on it)

// The tag says which body (bodies_logic.hpp: bit 31, and bits 29-30 flipped by slot - 1), taken from the thread's
// body slot: set around the body's create and its removal handlers (BodySlotScope). Each id is logged. The tagged ids
// each slot registered are kept, so two bodies whose nodes would still meet (the resource holding two ids that differ
// only in bits 29-30) are named in the log: that would bring back the eleventh test's cross-link between bodies.
SRWLOCK g_tags_lock = SRWLOCK_INIT;
struct TagSeen {
    std::uint32_t tagged;
    int slot;
};
std::vector<TagSeen> g_tags_seen;  // at most 256: ids repeat at every create of a body
std::atomic<int> g_tag_clash_logs{0};

void NoteTag(std::uint32_t tagged, int slot) {
    if (!tagged) return;
    int other = 0;
    AcquireSRWLockExclusive(&g_tags_lock);
    bool known = false;
    for (const TagSeen& t : g_tags_seen) {
        if (t.tagged != tagged) continue;
        if (t.slot == slot) known = true;
        else other = t.slot;
    }
    if (!known && g_tags_seen.size() < 256) g_tags_seen.push_back({tagged, slot});
    ReleaseSRWLockExclusive(&g_tags_lock);
    if (other && g_tag_clash_logs.fetch_add(1) < 20)
        LOG("[baggage] WARNING: body %d's tagged id %08X is also body %d's: their nodes can link with each other "
            "(docs/three-player.md, Bodies)", slot, tagged, other);
}

void __fastcall RegisterDetour(void* self, void* node) {
    if (node && InPartnerScope()) {
        const int slot = CurrentBodySlot();
        auto* id = reinterpret_cast<std::uint32_t*>(static_cast<char*>(node) + 0x20);
        auto* parent_id = reinterpret_cast<std::uint32_t*>(static_cast<char*>(node) + 0x38);
        const std::uint32_t was_id = *id, was_parent = *parent_id;
        *id = bodies::TagBodyId(*id, slot);
        *parent_id = bodies::TagBodyId(*parent_id, slot);
        LOG("[baggage] body %d's node %p: id %08X -> %08X, parent id %08X -> %08X (real ids use bits 29-30: %s)", slot,
            node, was_id, *id, was_parent, *parent_id,
            bodies::IdUsesIndexBits(was_id) || bodies::IdUsesIndexBits(was_parent) ? "yes" : "no");
        if (bodies::IsBodyId(was_id) || bodies::IsBodyId(was_parent))
            LOG("[baggage] WARNING: body %d's node %p already had bit 31 (%08X / %08X): registered twice, or real ids "
                "use it now", slot, node, was_id, was_parent);
        NoteTag(*id, slot);
    }
    g_register(self, node);
}

// Every carrier search (the cargo menu's targets at a terminal 0x11D05E0, the nearby search 0x11CF910) asks this filter
// about each root node. It lets character roots through, so the prepare-mission menu took the body as a carrier and
// its commit synced the body's display copies (id ~0) back: the lookup by id returned null and the game wrote through
// it (docs/re/order-commit-crash.md). The body's nodes are never a search result.
using QualifiesFn = bool(__fastcall*)(void* mgr, void* node, std::uint32_t flags);
QualifiesFn g_qualifies = nullptr;
std::atomic<int> g_refused_nodes{0};

std::atomic<unsigned long> g_partner_handin{0};
std::atomic<unsigned long> g_shared_handin{0};
std::atomic<void*> g_handin_vehicle{nullptr};  // with g_partner_handin: that vehicle's node too

bool __fastcall QualifiesDetour(void* mgr, void* node, std::uint32_t flags) {
    if (g_partner_handin.load(std::memory_order_relaxed) == GetCurrentThreadId()) {  // only the bodies' nodes
        const bool body = node && mgr && (Field<std::uint32_t>(node, 0x20) & kPartnerIdBit) &&
                          node != Field<void*>(mgr, 0x24288) && node != Field<void*>(mgr, 0x24290);
        return (body || (node && node == g_handin_vehicle.load(std::memory_order_relaxed))) && g_qualifies(mgr, node, flags);
    }
    if (node && mgr && (Field<std::uint32_t>(node, 0x20) & kPartnerIdBit) && node != Field<void*>(mgr, 0x24288) &&
        node != Field<void*>(mgr, 0x24290) && g_shared_handin.load(std::memory_order_relaxed) != GetCurrentThreadId()) {
        if (g_refused_nodes.fetch_add(1) < 5)
            LOG("[baggage] a carrier search skipped the body's node %p (flags %X)", node, flags);
        return false;
    }
    return g_qualifies(mgr, node, flags);
}

// The cargo labels' per-frame pass 0x11C3B70 (in the manager update 0x11BBEB0, under the manager lock) reads
// [[B+0xC0]+0x39] for every record whose +0xD0 block is set, with no check of the def +0xC0 (0x11C4F21). A record with
// the block but no def crashed a guest there (issue #22; cause still open: the def lookup 0x1224010 leaves an old block
// when it finds no def). Before each pass, every record it can take (its four lists, docs/re/cargo-labels.md) is
// checked: the def is looked up again from the item; if there is still none the block is dropped (leaked, 0x38 bytes;
// no reader needs it without a def). Each case is logged.
using LabelPassFn = void(__fastcall*)(void* mgr, float dt);
using LookupFn = void(__fastcall*)(void* baggage);
LabelPassFn g_label_pass = nullptr;
std::atomic<int> g_label_fixes{0};
constexpr std::ptrdiff_t kLabelLists[4][2] = {{0x70, 0x78}, {0xF0, 0xF8}, {0x110, 0x118}, {0x100, 0x108}};

void CallLookupC0(void* b) {
    __try {
        reinterpret_cast<LookupFn>(Get().baggage_lookup_c0)(b);
    } __except (EXCEPTION_CONTINUE_SEARCH) {  // inside the engine with its lock: let the game crash and dump
    }
}

void FixLabelRecord(void* b) {
    const void* item = Field<void*>(b, 0x38);
    void* block = Field<void*>(b, 0xD0);
    if (item && Get().baggage_lookup_c0) CallLookupC0(b);
    const void* def = Field<void*>(b, 0xC0);
    if (!def) *reinterpret_cast<void**>(static_cast<char*>(b) + 0xD0) = nullptr;
    if (g_label_fixes.fetch_add(1) < 20)
        LOG("[baggage] record %p (id %llX, name code %08X, case type %u, state %u, flags E8 %08X, slot %p, entity %p) "
            "had a block (%p) but no def: %s", b, static_cast<unsigned long long>(Field<std::uint64_t>(b, 0x18)),
            Field<std::uint32_t>(item, 0x44), Field<std::uint8_t>(item, 0x49), Field<std::uint8_t>(b, 0x83),
            Field<std::uint32_t>(b, 0xE8), Field<void*>(b, 0x98), Field<void*>(b, 0xF8), block,
            def ? "its def was found again from its item" : item ? "its item has none: the block was dropped"
                                                                : "no item: the block was dropped");
}

SRWLOCK g_unlabelled_lock = SRWLOCK_INIT;
std::vector<const void*> g_unlabelled, g_unlabelled_shared;  // under g_unlabelled_lock
std::atomic<int> g_unlabelled_logs{0};

// The pass only reads list 1 (+0x70 count, +0x78 array; it writes no list: docs/re/cargo-labels.md): the records in
// g_unlabelled are moved to its end and the count lowered for the pass; then the order and the count are put back.
// Runs under the manager's lock (the update takes it before the pass), as every writer of the list does.
void __fastcall LabelPassWithout(void* mgr, float dt) {
    std::vector<const void*> skip;
    AcquireSRWLockShared(&g_unlabelled_lock);
    skip = g_unlabelled;
    skip.insert(skip.end(), g_unlabelled_shared.begin(), g_unlabelled_shared.end());
    ReleaseSRWLockShared(&g_unlabelled_lock);
    auto* count = reinterpret_cast<std::int32_t*>(static_cast<char*>(mgr) + kLabelLists[0][0]);
    void** list = Field<void**>(mgr, kLabelLists[0][1]);
    const std::int32_t n = *count;
    if (skip.empty() || !list || n <= 0 || n > 0x10000) return g_label_pass(mgr, dt);
    std::vector<void*> saved(list, list + n), kept, left_out;
    for (void* b : saved) (std::find(skip.begin(), skip.end(), b) != skip.end() ? left_out : kept).push_back(b);
    if (left_out.empty()) return g_label_pass(mgr, dt);
    std::copy(kept.begin(), kept.end(), list);
    std::copy(left_out.begin(), left_out.end(), list + kept.size());
    *count = static_cast<std::int32_t>(kept.size());
    g_label_pass(mgr, dt);
    const bool same = *count == static_cast<std::int32_t>(kept.size()) && Field<void**>(mgr, kLabelLists[0][1]) == list;
    if (same) {
        std::copy(saved.begin(), saved.end(), list);
        *count = n;
    }
    if (!same || g_unlabelled_logs.fetch_add(1) < 5)
        LOG("[baggage] label pass: %zu held or hidden piece(s) left out of its list (%d records)%s", left_out.size(), n,
            same ? "" : "; WARNING: the list changed during the pass: left as the pass made it");
}

// The order's own marker (orange or red, not the cargo label): the game adds one per piece to its list each frame, at the
// record's place. The pieces in g_unmarked are not added; the To-Do is not told anything here (docs/re/cargo-labels.md).
using OrderMarkerFn = void(__fastcall*)(void*, const void*, const void*, const void*, std::int32_t, std::uint8_t);
OrderMarkerFn g_order_marker = nullptr;
SRWLOCK g_unmarked_lock = SRWLOCK_INIT;
std::vector<std::uint64_t> g_unmarked, g_unmarked_shared;  // under g_unmarked_lock
std::atomic<std::uint64_t> g_unmarked_last{0};

void __fastcall OrderMarkerDetour(void* controller, const void* pos, const void* order, const void* b, std::int32_t index, std::uint8_t kind) {
    const auto id = Field<std::uint64_t>(b, 0x18);
    AcquireSRWLockShared(&g_unmarked_lock);
    const bool skip = std::find(g_unmarked.begin(), g_unmarked.end(), id) != g_unmarked.end() ||
                      std::find(g_unmarked_shared.begin(), g_unmarked_shared.end(), id) != g_unmarked_shared.end();
    ReleaseSRWLockShared(&g_unmarked_lock);
    if (!skip) return g_order_marker(controller, pos, order, b, index, kind);
    if (g_unmarked_last.exchange(id) != id)
        LOG("[baggage] the order's marker of piece %llX is not shown: another player carries it", static_cast<unsigned long long>(id));
}

void __fastcall LabelPassDetour(void* mgr, float dt) {
    if (mgr) {
        for (const auto& l : kLabelLists) {
            const auto n = Field<std::int32_t>(mgr, l[0]);
            const auto* list = Field<void* const*>(mgr, l[1]);
            for (std::int32_t i = 0; list && i < n && i < 0x10000; ++i) {
                void* b = Field<void*>(list, i * 8);
                if (b && Field<void*>(b, 0xD0) && !Field<void*>(b, 0xC0)) FixLabelRecord(b);
            }
        }
        LabelPassWithout(mgr, dt);
        return;
    }
    g_label_pass(mgr, dt);
}

// The same bad record crashed a guest outside the label pass (2026-12-11 18:33:54): the fabricator's material count
// 0x1711360 gathers the backpack's records with 0x1188220 and reads [[B+0xC0]+0x39] for each with +0xD0 set
// (DS2.exe+0x17113E4, reading 0x39: the def was null). The record was an order's cargo the game had just made for the
// guest (18:33:38, "new baggage requested", name 770C1626, carried). 0x1188220 has 128 callers, so its output is
// checked after each call: a record with the block but no def loses the block (no def lookup here: callers may not
// hold the manager lock). Worker threads may call it: no lock, no allocation, only a counted log.
using CarrierRecordsFn = void(__fastcall*)(void* carrier, void* list);
CarrierRecordsFn g_carrier_records = nullptr, g_carrier_records_flagged = nullptr;
std::atomic<int> g_record_fixes{0};

void DropDeflessBlocks(void* list, std::int32_t before) {
    if (!list) return;
    const std::int32_t after = Field<std::int32_t>(list, 0x12000);
    for (std::int32_t i = before < 0 ? 0 : before; i < after && i < 0x2400; ++i) {
        void* b = Field<void*>(list, i * 8);
        if (!b || !Field<void*>(b, 0xD0) || Field<void*>(b, 0xC0)) continue;
        *reinterpret_cast<void**>(static_cast<char*>(b) + 0xD0) = nullptr;
        if (g_record_fixes.fetch_add(1) < 20)
            LOG("[baggage] record %p (id %llX) in a carrier list had a block but no def: the block was dropped", b,
                static_cast<unsigned long long>(Field<std::uint64_t>(b, 0x18)));
    }
}

void __fastcall CarrierRecordsDetour(void* carrier, void* list) {
    const std::int32_t before = list ? Field<std::int32_t>(list, 0x12000) : 0;
    g_carrier_records(carrier, list);
    DropDeflessBlocks(list, before);
}
void __fastcall CarrierRecordsFlaggedDetour(void* carrier, void* list) {
    const std::int32_t before = list ? Field<std::int32_t>(list, 0x12000) : 0;
    g_carrier_records_flagged(carrier, list);
    DropDeflessBlocks(list, before);
}

// The cargo menu's commit of one slot 0x1196410 (real, copy): each record of the menu's copy is written back to the real one, and
// where the real one has a +0xD0 block the copy's is read unchecked (0x119654A). DropDeflessBlocks had taken the copy's block
// (made while the def was missing) and the real one kept its own: the host's crash at a terminal, 2026-12-27 01:25:12. For the
// commit such a copy borrows the real one's block, so the block is written onto itself.
using SlotSyncFn = std::uint64_t(__fastcall*)(void* real, void* copy, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t);
SlotSyncFn g_slot_sync = nullptr;
std::atomic<int> g_borrow_logs{0};

void* RealRecord(std::uint64_t id) {  // as the game's 0x11D6D10
    void* mgr = nullptr;
    ReadMemory(Get().baggage_manager, &mgr, 8);
    char* pool = Field<char*>(mgr, 0x38);
    const std::uint64_t index = (id >> 41) & 0x7FFF;
    if (!pool || id == ~0ull || index >= static_cast<std::uint64_t>(std::max(0, Field<std::int32_t>(mgr, 0x30)))) return nullptr;
    char* b = pool + index * 0x160;
    const auto state = Field<std::uint8_t>(b, 0x83);
    return state != 0 && state != 3 && Field<std::uint64_t>(b, 0x18) == id ? b : nullptr;
}

std::uint64_t __fastcall SlotSyncDetour(void* real, void* copy, std::uint64_t c, std::uint64_t d, std::uint64_t e, std::uint64_t f) {
    std::vector<void*> borrowed;
    const auto stacks = Field<std::int32_t>(copy, 0x10);
    void* const* stack = Field<void* const*>(copy, 0x18);
    for (std::int32_t i = 0; stack && i < stacks && i < 0x400; ++i) {
        const auto n = Field<std::int32_t>(stack[i], 0x108);
        void* const* records = Field<void* const*>(stack[i], 0x110);
        for (std::int32_t k = 0; records && k < n && k < 0x2400; ++k) {
            void* b = records[k];
            if (!b || Field<void*>(b, 0xD0)) continue;
            const auto id = Field<std::uint64_t>(b, 0x18);
            void* block = Field<void*>(RealRecord(id), 0xD0);
            if (!block) continue;
            *reinterpret_cast<void**>(static_cast<char*>(b) + 0xD0) = block;
            borrowed.push_back(b);
            if (g_borrow_logs.fetch_add(1) < 20)
                LOG("[baggage] the cargo menu's copy %p of piece %llX had lost its block: the piece keeps its own", b,
                    static_cast<unsigned long long>(id));
        }
    }
    const int number = trace::NoteSlotSync(real, copy);
    const std::uint64_t r = g_slot_sync(real, copy, c, d, e, f);
    trace::NoteSlotSyncDone(number);
    for (void* b : borrowed) *reinterpret_cast<void**>(static_cast<char*>(b) + 0xD0) = nullptr;  // not the copy's to free
    return r;
}

// The world's spatial index insert 0x11CD730 (mgr+0x242D0). When a carrier goes away its slot drop 0x11873B0 puts each
// baggage it held into the world through it (it returns to +0x24B of the drop). Inside a PartnerScope that is the
// partner's body's baggage (its worn boots): recorded, so it can be deleted once the body and its entities are gone.
using ReleaseFn = void(__fastcall*)(void* manager, void* baggage);
ReleaseFn g_release = nullptr;
constexpr std::uintptr_t kSlotDropReturn = 0x24B;

struct Dropped {
    void* baggage;
    std::uint64_t id;  // [b+0x18]: -1 once the game reset it; the pool slot can be reused after
    bool at_removal;   // dropped while the body was being removed (else: while it was made)
    void* manager;     // the baggage manager it was dropped into
    int slot;          // which body's carrier dropped it (the thread's body slot)
};
SRWLOCK g_drops_lock = SRWLOCK_INIT;
std::vector<Dropped> g_drops;  // every body's; each slot takes only its own
std::atomic<bool> g_removing_body[bodies::kSlots];

struct Deleted {
    void* baggage;
    std::uint64_t id;
    int frames;
};
std::vector<Deleted> g_deleted;  // game thread only

// A display copy (+0xE8 bit 1, from the manager's copy pool): never the game's delete (it would push a bogus index onto
// the main pool's free list), and the world insert ignores it anyway.
bool IsDisplayCopy(const void* baggage) { return (Field<std::uint32_t>(baggage, 0xE8) & 2) != 0; }

// An inventory pass 0x11E79E0 the inventory component runs when it is added (0xE8F6B0): it clones the LOCAL player's
// cargo into display copies, can detach and re-place the real records, and can delete some (0x11EAE50). When the
// partner's body is made it ran over your cargo (the stack seen in mid-air at a join). Skipped for the body: its only
// result there is a flag of the body's own inventory component (+0x4BBA).
// The three inventory page builders all publish to the same process-wide selector.
using WheelFn = void(__fastcall*)(void*);
WheelFn g_wheel[3]{};
bool g_guard_wheel = false;

template<int Page>
void __fastcall WheelDetour(void* inventory) {
    if (g_guard_wheel && inventory) {
        void* owner = Field<void*>(inventory, 0x58);
        void* local = WheelLocalDuringCreation();
        const bool partner = owner && (local || SlotOfBody(owner) > 0);
        if (partner) {
            if (!local) local = LocalPlayerEntity();
            if (bodies::SkipWheelBuild(partner, owner, inventory, local, Field<void*>(local, 0x56D0))) {
                static std::atomic<unsigned> skips{0};
                if (skips.fetch_add(1) < 24) {
                    LOG("[wheel] blocked partner page %d", Page);
                    if constexpr (Page == 2) LogWheelPages("protected");
                }
                return;
            }
        }
    }
    g_wheel[Page](inventory);
}

using RearrangeFn = bool(__fastcall*)();
RearrangeFn g_rearrange = nullptr;
std::atomic<int> g_rearrange_skips{0};

bool __fastcall RearrangeDetour() {
    if (InPartnerScope()) {
        if (g_rearrange_skips.fetch_add(1) < 10)
            LOG("[baggage] the body's inventory pass over your cargo: skipped");
        return false;
    }
    return g_rearrange();
}

void __fastcall ReleaseDetour(void* manager, void* baggage) {
    const std::uintptr_t from = reinterpret_cast<std::uintptr_t>(_ReturnAddress()) -
                                reinterpret_cast<std::uintptr_t>(Get().slot_detach_all);
    if (baggage && from == kSlotDropReturn && InPartnerScope() && !IsDisplayCopy(baggage)) {
        const int slot = CurrentBodySlot();
        const Dropped d{baggage, Field<std::uint64_t>(baggage, 0x18),
                        g_removing_body[slot].load() || InRemovalScope(), manager, slot};
        AcquireSRWLockExclusive(&g_drops_lock);
        if (g_drops.size() < 4096) g_drops.push_back(d);
        ReleaseSRWLockExclusive(&g_drops_lock);
        const void* item = Field<void*>(baggage, 0x38);  // its DSGameBaggageListItem
        LOG("[baggage] body %d's carrier dropped baggage %p (id %llX, name code %08X, case type %u, mission %u, "
            "state %u) into the world %s", slot, baggage, static_cast<unsigned long long>(d.id), Field<std::uint32_t>(item, 0x44),
            Field<std::uint8_t>(item, 0x49), Field<std::uint32_t>(item, 0x74), Field<std::uint8_t>(baggage, 0x83),
            d.at_removal ? "while it was removed" : "while it was made");
    }
    g_release(manager, baggage);
}

using DeleteFn = void(__fastcall*)(void* manager, void* baggage);

bool CallDelete(void* fn, void* manager, void* baggage) {
    __try {
        reinterpret_cast<DeleteFn>(fn)(manager, baggage);
        return true;
    } __except (EXCEPTION_CONTINUE_SEARCH) {  // inside the engine with its locks: let the game crash and dump
        return false;
    }
}

}  // namespace

void SetPartnerHandIn(unsigned long thread, void* vehicle) { g_handin_vehicle.store(vehicle), g_partner_handin.store(thread); }
void SetSharedHandIn(unsigned long thread) { g_shared_handin.store(thread); }

void LogWheelPages(const char* event) {
    auto* root = Field<void*>(Get().wheel_data_global, 0);
    auto* data = Field<void*>(root, 0x58);
    if (!data) {
        LOG("[wheel] %s pages unavailable", event);
        return;
    }
    LOG("[wheel] %s counts %d %d %d %d", event, Field<unsigned char>(data, 0x3A5),
        Field<unsigned char>(data, 0xFE9B), Field<unsigned char>(data, 0x109BC),
        Field<unsigned char>(data, 0x19543));
}

namespace {
// The world lifecycle dispatcher (?, int event 0..8). At event 5, the change to another map, it lets go of the entity of every record in the
// manager's list (count +0x60, records +0x68) and reads each one unchecked (0x1EC7085). A piece on a guest's body has none once that body
// went: crash DS2.exe+0x134D66 at the plate gate, 2026-12-31 01:13:23. Such a one is out of the list for that call: nothing is to be done for it.
using LifecycleFn = std::uint64_t(__fastcall*)(std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t);
LifecycleFn g_lifecycle = nullptr;
std::uint64_t __fastcall LifecycleDetour(std::uint64_t a, std::uint64_t event, std::uint64_t c, std::uint64_t d, std::uint64_t e, std::uint64_t f) {
    LOG("[world] lifecycle event %d", static_cast<int>(event));
    void* mgr = nullptr;
    if (static_cast<int>(event) != 5 || !ReadMemory(Get().baggage_manager, &mgr, 8) || !mgr) return g_lifecycle(a, event, c, d, e, f);
    auto* const count = reinterpret_cast<std::int32_t*>(static_cast<char*>(mgr) + 0x60);
    const std::int32_t all = *count;
    std::vector<void*> without;
    if (void** list = Field<void**>(mgr, 0x68); list && all > 0 && all < 0x10000) {
        void** const end = std::stable_partition(list, list + all, [](void* b) { return b && Field<void*>(b, 0xF8); });
        without.assign(end, list + all);
        *count = static_cast<std::int32_t>(end - list);
    }
    const std::uint64_t r = g_lifecycle(a, event, c, d, e, f);
    if (without.empty()) return r;
    void** const list = Field<void**>(mgr, 0x68);
    std::size_t back = 0;
    for (void* b : without)
        if (list && *count < all) list[(*count)++] = b, ++back;
    selfcheck::Auto("map-change-cargo", back == without.size(), "the map changed with %zu cargo piece(s) without a model: kept from the game's clean-up, %zu back in its list", without.size(), back);
    return r;
}
}  // namespace

bool InstallBaggageGuard() {
    // All needed: without the drop record and the delete, a removed body leaves its boots in the world with no entity.
    const bool ok = Get().baggage_register && Get().baggage_release && Get().baggage_delete && Get().baggage_manager &&
                    hooks::Create("baggage_register", Get().baggage_register, &RegisterDetour, &g_register) &&
                    hooks::Create("baggage_release", Get().baggage_release, &ReleaseDetour, &g_release);
    // Needed for any menu at a terminal while the body is near: without it confirming an order crashes.
    if (ok && !(Get().baggage_node_qualifies &&
                hooks::Create("baggage_node_qualifies", Get().baggage_node_qualifies, &QualifiesDetour, &g_qualifies)))
        LOG("[baggage] the carrier search filter could not be hooked: confirming cargo at a terminal with the partner "
            "near can crash");
    g_guard_wheel = ok && Get().wheel_primary && Get().wheel_equipment && Get().wheel_actions &&
        hooks::Create("wheel_primary", Get().wheel_primary, &WheelDetour<0>, &g_wheel[0]) &&
        hooks::Create("wheel_equipment", Get().wheel_equipment, &WheelDetour<1>, &g_wheel[1]) &&
        hooks::Create("wheel_actions", Get().wheel_actions, &WheelDetour<2>, &g_wheel[2]);
    LOG("[wheel] partner guard %s", g_guard_wheel ? "ready" : "unavailable");
    // Not required: without it a made body runs one inventory pass over your cargo (as every build before did).
    if (ok && !(Get().inventory_rearrange &&
                hooks::Create("inventory_rearrange", Get().inventory_rearrange, &RearrangeDetour, &g_rearrange)))
        LOG("[baggage] the inventory pass could not be hooked: making the body sorts your cargo once");
    // Not tied to the others: a guard on a game crash, in or out of a session.
    if (!(Get().baggage_label_pass &&
          hooks::Create("baggage_label_pass", Get().baggage_label_pass, &LabelPassDetour, &g_label_pass)))
        LOG("[baggage] the cargo labels' pass could not be guarded: a record with a block but no def can crash it");
    if (!(Get().order_piece_marker &&
          hooks::Create("order_piece_marker", Get().order_piece_marker, &OrderMarkerDetour, &g_order_marker)))
        LOG("[baggage] the orders' piece markers could not be hooked: one follows the player who carries your order's cargo");
    if (!(Get().carrier_records &&
          hooks::Create("carrier_records", Get().carrier_records, &CarrierRecordsDetour, &g_carrier_records)))
        LOG("[baggage] the carrier record lists could not be guarded: a record with a block but no def can crash the "
            "fabricator");
    if (!(Get().carrier_records_flagged && hooks::Create("carrier_records_flagged", Get().carrier_records_flagged,
                                                         &CarrierRecordsFlaggedDetour, &g_carrier_records_flagged)))
        LOG("[baggage] the flagged carrier record lists could not be guarded");
    if (!(Get().lifecycle_event && hooks::Create("lifecycle_event", Get().lifecycle_event, &LifecycleDetour, &g_lifecycle)))
        LOG("[baggage] the change of maps could not be guarded: a piece on another player's body can crash it");
    if (!(Get().slot_sync && hooks::Create("slot_sync", Get().slot_sync, &SlotSyncDetour, &g_slot_sync)))
        LOG("[baggage] the cargo menu's commit could not be guarded: a copy without its block can crash it");
    return ok;
}

void SetRemovingBody(int slot, bool removing) {
    if (bodies::ValidSlot(slot)) g_removing_body[slot].store(removing);
}

// A record's flag bit 0 says "my place is my entity's": the game's copy of the records for its jobs (0x11C5065) then
// reads the entity at +0xF8 without a check. A host's piece dropped by a guest's body kept the bit after its entity went
// with the body: crash DS2.exe+0x11C508E, 2026-12-19 21:41. Without an entity the bit is cleared: its own place is used.
void ClearStaleEntityFlag(void* b) {
    if (!b || Field<void*>(b, 0xF8) || !(Field<std::uint32_t>(b, 0xE8) & 1)) return;
    _InterlockedAnd(reinterpret_cast<volatile long*>(static_cast<char*>(b) + 0xE8), ~1L);
    static int s_logs = 0;
    if (s_logs < 40 && ++s_logs)
        LOG("[baggage] %p (id %llX) has no entity but said its place is its entity's: cleared", b,
            static_cast<unsigned long long>(Field<std::uint64_t>(b, 0x18)));
}

int DeleteBodyDrops(int body_slot, bool last_try) {
    AcquireSRWLockExclusive(&g_drops_lock);
    std::vector<Dropped> drops;  // this body's; the others' stay for their own removal
    for (auto it = g_drops.begin(); it != g_drops.end();) {
        if (it->slot == body_slot) {
            drops.push_back(*it);
            it = g_drops.erase(it);
        } else {
            ++it;
        }
    }
    ReleaseSRWLockExclusive(&g_drops_lock);
    void* mgr = nullptr;
    ReadMemory(Get().baggage_manager, &mgr, 8);
    std::vector<Dropped> wait;
    for (const Dropped& d : drops) {
        const char* b = static_cast<const char*>(d.baggage);
        const auto id = Field<std::uint64_t>(b, 0x18);
        const auto state = Field<std::uint8_t>(b, 0x83);
        const auto flags = Field<std::uint32_t>(b, 0xE8);
        const auto flags2 = Field<std::uint32_t>(b, 0xEC);
        void* slot = Field<void*>(b, 0x98);
        void* entity = Field<void*>(b, 0xF8);  // its realized entity (+0x20), a weak link the entity's removal clears
        if (flags & 2) {  // a display copy: the copy pool's, never the game's delete (IsDisplayCopy)
            LOG("[baggage] dropped %p is a display copy: left to the copy pool", b);
            continue;
        }
        if (mgr != d.manager) {  // a reload replaced the baggage manager (and the world): not ours to delete any more
            LOG("[baggage] dropped %p: the baggage manager was replaced since (%p, now %p): left", b, d.manager, mgr);
            continue;
        }
        if (!d.at_removal) {
            // Made with the body and dropped then: only logged, to see what becomes of them.
            LOG("[baggage] made-time drop %p: id %llX (was %llX), state %u, flags %08X %08X, slot %p, entity link %p", b,
                static_cast<unsigned long long>(id), static_cast<unsigned long long>(d.id), state, flags, flags2, slot,
                entity);
            continue;
        }
        if (id != d.id || (state != 1 && state != 2) || (flags & 8) || slot) {
            LOG("[baggage] dropped %p: no longer a loose baggage (id %llX, was %llX, state %u, flags %08X, slot %p): left",
                b, static_cast<unsigned long long>(id), static_cast<unsigned long long>(d.id), state, flags, slot);
            continue;
        }
        if (floor::HostTracks(id)) {  // real cargo on the body: the host's piece, kept (the floor takes it back)
            ClearStaleEntityFlag(d.baggage);
            // Without an entity it must not stay in the world index: the world query reads it unchecked (0x11D2156).
            std::string what = "it has its entity";
            if (!entity) floor::MovePiece(d.baggage, floor::PieceMove::away, nullptr, nullptr, &what);
            LOG("[baggage] dropped %p (id %llX) is your piece a guest carried: kept, not deleted (%s; %s the world index)", b,
                static_cast<unsigned long long>(id), what.c_str(), Field<std::uint64_t>(b, 0x08) ? "in" : "out of");
            continue;
        }
        if (entity && !last_try) {  // its entity not removed yet: deleting now would remove it on the game's worker,
            wait.push_back(d);      // where the reset also clears local player fields (0x1222290)
            continue;
        }
        if (entity) {
            LOG("[baggage] dropped %p still has its entity link %p: not deleted (it stays in the world)", b, entity);
            continue;
        }
        if (flags2 & 0x40000) {  // would be moved to a lost-property carrier instead of deleted
            auto* f2 = reinterpret_cast<std::uint32_t*>(const_cast<char*>(b) + 0xEC);
            _InterlockedAnd(reinterpret_cast<volatile long*>(f2), ~0x40000L);
        }
        const bool ok = mgr && CallDelete(Get().baggage_delete, mgr, d.baggage);
        if (ok && g_deleted.size() < 64) g_deleted.push_back({d.baggage, id, 0});
        LOG("[baggage] dropped %p (id %llX, flags %08X %08X): deleted %s", b, static_cast<unsigned long long>(id), flags,
            flags2, ok ? "ok" : "FAILED");
    }
    if (!wait.empty()) {
        AcquireSRWLockExclusive(&g_drops_lock);
        g_drops.insert(g_drops.end(), wait.begin(), wait.end());
        ReleaseSRWLockExclusive(&g_drops_lock);
    }
    return static_cast<int>(wait.size());
}

void WatchDeletedDrops() {
    for (std::size_t i = 0; i < g_deleted.size();) {
        Deleted& d = g_deleted[i];
        const char* b = static_cast<const char*>(d.baggage);
        const auto id = Field<std::uint64_t>(b, 0x18);
        ++d.frames;
        if (id != d.id) {
            LOG("[baggage] deleted %p (id %llX) was reset by the game %d frames later: gone", b,
                static_cast<unsigned long long>(d.id), d.frames);
        } else if (d.frames >= 600) {
            LOG("[baggage] deleted %p (id %llX) is still not reset 600 frames later (state %u, flags %08X %08X, slot %p, "
                "entity link %p): it may still be in the world", b, static_cast<unsigned long long>(id),
                Field<std::uint8_t>(b, 0x83), Field<std::uint32_t>(b, 0xE8), Field<std::uint32_t>(b, 0xEC),
                Field<void*>(b, 0x98), Field<void*>(b, 0xF8));
        } else {
            ++i;
            continue;
        }
        g_deleted.erase(g_deleted.begin() + static_cast<std::ptrdiff_t>(i));
    }
}

void SetUnlabelled(std::vector<const void*> records, bool shared) {
    AcquireSRWLockExclusive(&g_unlabelled_lock);
    (shared ? g_unlabelled_shared : g_unlabelled).swap(records);
    ReleaseSRWLockExclusive(&g_unlabelled_lock);
}

void SetUnmarked(std::vector<std::uint64_t> ids, bool shared) {
    AcquireSRWLockExclusive(&g_unmarked_lock);
    (shared ? g_unmarked_shared : g_unmarked).swap(ids);
    ReleaseSRWLockExclusive(&g_unmarked_lock);
}

unsigned LabelListsHolding(const void* mgr, const void* b) {
    unsigned mask = 0;
    if (!mgr || !b) return mask;
    for (int k = 0; k < 4; ++k) {
        const auto n = Field<std::int32_t>(mgr, kLabelLists[k][0]);
        const auto* list = Field<void* const*>(mgr, kLabelLists[k][1]);
        for (std::int32_t i = 0; list && i < n && i < 0x10000; ++i)
            if (Field<void*>(list, i * 8) == b) {
                mask |= 1u << k;
                break;
            }
    }
    return mask;
}

std::vector<void*> BaggageNodes() {
    std::vector<void*> out;
    void* mgr = nullptr;
    if (!Get().baggage_manager || !ReadMemory(Get().baggage_manager, &mgr, 8) || !mgr) return out;
    const auto n = Field<std::int32_t>(mgr, kCount);
    const auto* list = Field<void* const*>(mgr, kList);
    if (!list || n <= 0 || n > 1024) return out;
    for (std::int32_t i = 0; i < n; ++i) out.push_back(Field<void*>(list, i * 8));
    return out;
}

void LogBaggage(const char* when, const std::vector<void*>& ours) {
    const std::vector<void*> nodes = BaggageNodes();
    LOG("[baggage] %s: %zu registered nodes (the body's, *, and those linked with them:)", when, nodes.size());
    for (void* n : nodes) {
        // Only the body's nodes and the nodes linked with them.
        const std::vector<void*> children = Children(n);
        bool linked = Ours(ours, n) || Ours(ours, Field<void*>(n, 0x40));
        for (void* c : children) linked = linked || Ours(ours, c);
        if (!linked) continue;
        std::string kids;
        for (void* c : children) {
            char one[40];
            std::snprintf(one, sizeof(one), " %p%s", c, Ours(ours, c) ? "*" : "");
            kids += one;
        }
        void* parent = Field<void*>(n, 0x40);
        LOG("[baggage]   %p%s kind %u id %08X parent id %08X parent %p%s items %d children%s", n, Ours(ours, n) ? "*" : "",
            Field<std::uint8_t>(n, 0x10), Field<std::uint32_t>(n, 0x20), Field<std::uint32_t>(n, 0x38), parent,
            Ours(ours, parent) ? "*" : "", Field<std::int32_t>(n, 0x28), kids.empty() ? " none" : kids.c_str());
    }
}

namespace {
void LogSlots(const char* who, const void* node) {
    const auto n = Field<std::int32_t>(node, 0x28);
    const char* items = Field<const char*>(node, 0x30);
    if (!items || n <= 0 || n > 64) return;
    for (std::int32_t i = 0; i < n; ++i) {
        const char* slot = items + std::size_t(i) * 0x1D0;
        void* item = Field<void*>(slot, 8);
        if (!item) continue;
        LOG("[baggage]     %s slot %d: item %p %s, weight %.2f, flag %u", who, i, item, ClassName(item),
            Field<float>(slot, 0x28), Field<std::uint8_t>(slot, 0x2E));
    }
}
}  // namespace

void LogBaggageSlots(const char* when, const std::vector<void*>& ours) {
    const std::vector<void*> nodes = BaggageNodes();
    LOG("[baggage] what the body's nodes hold %s:", when);
    for (void* n : ours) {
        const std::uint32_t id = bodies::UntaggedId(Field<std::uint32_t>(n, 0x20), CurrentBodySlot());
        void* local = nullptr;
        for (void* m : nodes)
            if (!Ours(ours, m) && Field<std::uint32_t>(m, 0x20) == id) local = m;
        LOG("[baggage]   body node %p (id %08X), the player's node with that id: %p", n, id, local);
        LogSlots("body  ", n);
        if (local) LogSlots("player", local);
    }
}

int CutBaggageCrossLinks(const std::vector<void*>& ours) {
    if (!Get().baggage_set_parent || ours.empty()) return 0;
    int cut = 0;
    // Every node we can reach from the registered ones: ours with a parent that is not ours, and the reverse.
    std::vector<void*> todo = BaggageNodes(), seen;
    while (!todo.empty() && seen.size() < 2048) {
        void* n = todo.back();
        todo.pop_back();
        if (!n || Ours(seen, n)) continue;
        seen.push_back(n);
        for (void* c : Children(n)) todo.push_back(c);
        void* parent = Field<void*>(n, 0x40);
        if (!parent || Ours(ours, n) == Ours(ours, parent)) continue;
        LOG("[baggage] cutting %p%s from its parent %p%s", n, Ours(ours, n) ? "*" : "", parent, Ours(ours, parent) ? "*" : "");
        if (!CallSetParent(Get().baggage_set_parent, n)) return cut;
        ++cut;
    }
    return cut;
}

}  // namespace ds2coop::game
