#include "mod/floor.hpp"
#include "mod/dropper.hpp"
#include "mod/held_recovery.hpp"
#include "mod/feed.hpp"
#include "mod/post_guard.hpp"
#include "mod/posts.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "mod/baggage.hpp"
#include "mod/bodies_logic.hpp"
#include "mod/cargo.hpp"
#include "mod/floor_logic.hpp"
#include "mod/mission_recovery.hpp"
#include "mod/mission_ledger.hpp"
#include "mod/guest_carry.hpp"
#include "net/crypto.hpp"
#include "mod/game.hpp"
#include "mod/orderpicks.hpp"
#include "mod/puppet.hpp"
#include "mod/handinprobe.hpp"
#include "mod/hooks.hpp"
#include "mod/orderlog.hpp"
#include "mod/log.hpp"
#include "mod/orders.hpp"
#include "mod/score.hpp"
#include "mod/session.hpp"
#include "mod/vehicleprobe.hpp"
#include "mod/visit.hpp"
#include "mod/storage.hpp"
#include "mod/stationprobe.hpp"
#include "mod/edition.hpp"
#include "mod/selfcheck.hpp"
#include "net/floor.hpp"

namespace ds2coop::floor {

namespace {

using game::Get;
using game::WorldTransform;

template <class T>
T Rd(const void* base, std::size_t off) {
    T v{};
    if (base) game::ReadMemory(static_cast<const char*>(base) + off, &v, sizeof(v));
    return v;
}

// ---- Layout (docs/re/floor-cargo-spec.md, "Reads") ----
// DSBaggageManager
constexpr std::size_t kMgrReady = 0x10;                  // 0: no piece can be made (spec (1))
constexpr std::size_t kPoolCount = 0x30, kPool = 0x38;   // i32 count, Baggage[count] of 0x160 (find-by-id 0x11CABB0)
constexpr std::size_t kFreeIndices = 0x50;               // the free-index pool's count (spec (1), logged)
constexpr std::size_t kLiveCount = 0x60, kLiveList = 0x68;  // i32, Baggage**: every live record
constexpr std::size_t kNoEntities = 0x24250;             // != 0: the game makes no entities now (cargo.cpp)
constexpr std::size_t kNodeCount = 0x24268, kNodeList = 0x24270;  // i32, BaggageNode** (the walk 0x11D12F0 does)
constexpr std::size_t kQuotaUsed = 0x2434A, kQuotaCap = 0x2434C;  // u16 each, + category * 10 (spec (1))
constexpr std::size_t kLock = 0x36738;                   // the manager's SRW lock, not re-entrant (spec "game_calls")
constexpr std::size_t kStride = 0x160;
// Baggage record
constexpr std::size_t kId = 0x18, kMission = 0x28, kItem = 0x38, kTransform = 0x40, kArea = 0x80, kState = 0x83,
                      kCase = 0x84, kContents = 0x88, kAmount = 0x8C, kSlot = 0x98, kFlags = 0xE8, kFlags2 = 0xEC,
                      kEntity = 0xF8, kRecordRead = 0x100;
constexpr std::size_t kItemName = 0x44;                  // DSGameBaggageListItem: the name code
constexpr std::uint8_t kBodyHandSlot = 1;  // the body root's slot type 1 (ShowCargo's copies use 4..19): sharedcargo.cpp
constexpr std::uint8_t kStashKind = 0x11, kStashSlotType = 0x3F;  // Warehouse node kind 17, slot type 63 (spec (3))
constexpr std::uint64_t kLinkMask = 0xE00FFFFFFFFFFFFFull;  // a cargo piece's link (B+0x28) without its piece index
constexpr std::uint32_t kConsumedOnDetach = (1u << 5) | (1u << 12);  // both set: Detach consumes it (spec "game_calls")
constexpr std::uint32_t kNotShared2 = (1u << 1) | (1u << 6) | (1u << 20) | (1u << 21);  // B+0xEC (spec "Data")
constexpr std::uint32_t kNeverShared[] = {0x2A889790, 0x5E576A19, 0x648BD970, 0x4111FB17, 0x3041BD9B};

constexpr double kGuestRadius = 150, kHostRadius = 60, kStashMargin = 30;
constexpr double kOnBackHeight = 1.2;  // a held piece above the guest's reported position (z is up)
constexpr ULONGLONG kSettleMs = 3000;  // after a load: the world's pieces stream in before any floor work

// ---- Game calls: each alone (no C++ objects next to __try). A fault inside the engine leaves its state half done:
// as everywhere in the mod it goes on to the game's crash handler (EXCEPTION_CONTINUE_SEARCH), which dumps.
bool g_in_game_call = false;

using MoveIntoFn = std::uint8_t(__fastcall*)(void* slot, void* b, std::uint8_t);
using FirstPickFn = void(__fastcall*)(void* b, std::uint8_t, std::int32_t);
using DetachFn = std::uint8_t(__fastcall*)(void* slot, void* b, std::uint8_t, const WorldTransform*);
using SetTransformFn = void(__fastcall*)(void* b, const WorldTransform*, std::uint8_t move_entity, std::uint8_t);
using RequestFn = void*(__fastcall*)(void* mgr, std::uint64_t* out_id, void* request);
using RequestInitFn = void(__fastcall*)(void* request);
using DeleteFn = void(__fastcall*)(void* mgr, void* b);
using SlotByTypeFn = void*(__fastcall*)(void* node, std::uint8_t type);
using ItemByNameFn = void*(__fastcall*)(void*, std::uint32_t);
using MakeEntityFn = void(__fastcall*)(void* b);

std::uint8_t CallMoveInto(void* slot, void* b) {  // context L for the stash; a body's slot without the lock (MovePiece)
    g_in_game_call = true;
    std::uint8_t r = 0;
    __try {
        r = reinterpret_cast<MoveIntoFn>(Get().baggage_move_into)(slot, b, 1);
    } __except (EXCEPTION_CONTINUE_SEARCH) {
    }
    g_in_game_call = false;
    return r;
}
// The game's own answer, as its cargo menu asks it (kind of cargo, room, a truck's too). MoveInto itself never refuses.
bool CallFits(void* slot, void* b) {
    struct List {
        void* pieces[0x2400];
        std::int32_t count;
        std::int32_t pad;
    };
    static List s_in, s_out;  // game thread only; 72 KB each
    static_assert(offsetof(List, count) == 0x12000);
    if (!slot || !b || !Get().baggage_fits) return false;
    s_in.pieces[0] = b, s_in.count = 1, s_out.count = 0;
    __try {
        return reinterpret_cast<std::uint8_t(__fastcall*)(List*, void*, List*)>(Get().baggage_fits)(&s_in, slot, &s_out) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
void CallFirstPick(void* b) {  // context L
    g_in_game_call = true;
    __try {
        reinterpret_cast<FirstPickFn>(Get().baggage_first_pick)(b, 4, -1);
    } __except (EXCEPTION_CONTINUE_SEARCH) {
    }
    g_in_game_call = false;
}
std::uint8_t CallDetach(void* slot, void* b) {  // context L; null drop params: no placing (0x1186CA3)
    g_in_game_call = true;
    std::uint8_t r = 0;
    __try {
        r = reinterpret_cast<DetachFn>(Get().baggage_detach)(slot, b, 1, nullptr);
    } __except (EXCEPTION_CONTINUE_SEARCH) {
    }
    g_in_game_call = false;
    return r;
}
void CallSetTransform(void* b, const WorldTransform* t) {  // context L; 1: teleports the entity too
    g_in_game_call = true;
    __try {
        reinterpret_cast<SetTransformFn>(Get().baggage_set_transform)(b, t, 1, 0);
    } __except (EXCEPTION_CONTINUE_SEARCH) {
    }
    g_in_game_call = false;
}
void* CallSlotByType(void* node, std::uint8_t type) {  // context L
    g_in_game_call = true;
    void* r = nullptr;
    __try {
        r = reinterpret_cast<SlotByTypeFn>(Get().baggage_slot_by_type)(node, type);
    } __except (EXCEPTION_CONTINUE_SEARCH) {
    }
    g_in_game_call = false;
    return r;
}
// Making a piece's entity can reach code that takes the manager lock itself: under ours the game thread waited on
// itself (host freeze 2026-12-13 23:47:11, MovePiece -> CallMakeEntity -> lock wait). So while the mod holds that
// lock, a make is only noted (by record id) and done by MakeLater once the lock is let go.
bool g_lock_held = false;  // the mod holds the manager lock (RunLocked, MovePiece)
std::vector<std::uint64_t> g_make_later;
std::vector<std::uint64_t> g_pick_later;  // the same for the first pick-up step (TellPicked): it takes the lock too
void MakeEntityNow(void* b) {
    g_in_game_call = true;
    __try {
        reinterpret_cast<MakeEntityFn>(Get().baggage_make_entity)(b);
    } __except (EXCEPTION_CONTINUE_SEARCH) {
    }
    g_in_game_call = false;
}
void CallMakeEntity(void* b) {
    if (!g_lock_held) return MakeEntityNow(b);
    const std::uint64_t id = Rd<std::uint64_t>(b, kId);
    if (std::find(g_make_later.begin(), g_make_later.end(), id) == g_make_later.end()) g_make_later.push_back(id);
}
void CallRequestInit(void* request) {  // pure
    g_in_game_call = true;
    __try {
        reinterpret_cast<RequestInitFn>(Get().baggage_request_init)(request);
    } __except (EXCEPTION_CONTINUE_SEARCH) {
    }
    g_in_game_call = false;
}
void CallRequest(void* mgr, std::uint64_t* out, void* request) {  // context NL: takes the manager lock itself
    g_in_game_call = true;
    __try {
        reinterpret_cast<RequestFn>(Get().baggage_request)(mgr, out, request);
    } __except (EXCEPTION_CONTINUE_SEARCH) {
    }
    g_in_game_call = false;
}
void CallDelete(void* mgr, void* b) {  // context NL
    g_in_game_call = true;
    __try {
        reinterpret_cast<DeleteFn>(Get().baggage_delete)(mgr, b);
    } __except (EXCEPTION_CONTINUE_SEARCH) {
    }
    g_in_game_call = false;
}
// 0xB6C4C0 ignores its first argument (rcx) and scans the item list for edx (as cargo.cpp calls it). Only reads: a
// fault means the list is not there, so "unknown".
void* CallItemByName(std::uint32_t name) {
    __try {
        return reinterpret_cast<ItemByNameFn>(Get().baggage_item_by_name)(nullptr, name);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

// A fault in the mod's own floor code: logged, the floor turned off; inside a game call: the game's crash handler.
DWORD g_fault_code = 0;
void* g_fault_at = nullptr;
char g_fault_where[64] = "";
int Filter(EXCEPTION_POINTERS* ep) {
    if (g_in_game_call) return EXCEPTION_CONTINUE_SEARCH;
    const EXCEPTION_RECORD* er = ep->ExceptionRecord;
    char where[64] = "?";
    HMODULE m = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           static_cast<LPCWSTR>(er->ExceptionAddress), &m))
        std::snprintf(where, sizeof(where), "module %p +0x%llX", static_cast<void*>(m),
                      static_cast<unsigned long long>(static_cast<const char*>(er->ExceptionAddress) -
                                                      reinterpret_cast<const char*>(m)));
    // Logged after the handler (Guarded): a fault inside the logger would still hold its mutex here.
    g_fault_code = er->ExceptionCode, g_fault_at = er->ExceptionAddress;
    std::memcpy(g_fault_where, where, sizeof(where));
    return EXCEPTION_EXECUTE_HANDLER;
}
void LogFault() {
    LOG("[floor] fault: exception %08lX at %p (%s)", g_fault_code, g_fault_at, g_fault_where);
}
using WorkFn = void (*)(void* mgr, ULONGLONG now);
bool Guarded(WorkFn fn, void* mgr, ULONGLONG now) {
    __try {
        fn(mgr, now);
        return true;
    } __except (Filter(GetExceptionInformation())) {
        g_in_game_call = false;
        LogFault();
        return false;
    }
}

bool g_off = false;  // missing addresses or a fault: the floor stays off for this game run
bool g_salvage = false;  // set with a fault: give back what the connection changed once, then stay off

// Runs fn under the manager lock (context L). False if the lock was busy (next frame). The lock is released on every
// path the mod survives.
bool RunLocked(void* mgr, WorkFn fn, ULONGLONG now) {
    auto* lock = reinterpret_cast<PSRWLOCK>(static_cast<char*>(mgr) + kLock);
    if (!TryAcquireSRWLockExclusive(lock)) return false;
    g_lock_held = true;
    const bool ok = Guarded(fn, mgr, now);
    g_lock_held = false;
    ReleaseSRWLockExclusive(lock);
    if (!ok) {
        if (!g_off) g_salvage = true;
        g_off = true;
        LOG("[floor] fault in the floor code: shared floor off for this game run (what it changed is given back)");
    }
    return true;
}
void RunUnlocked(void* mgr, WorkFn fn, ULONGLONG now) {
    if (!Guarded(fn, mgr, now)) {
        if (!g_off) g_salvage = true;
        g_off = true;
        LOG("[floor] fault in the floor code: shared floor off for this game run (what it changed is given back)");
    }
}

// ---- Records ----
struct Rec {
    std::uint8_t raw[kRecordRead];
    template <class T>
    T At(std::size_t off) const {
        T v;
        std::memcpy(&v, raw + off, sizeof(v));
        return v;
    }
};
bool ReadRec(const void* b, Rec* r) { return b && game::ReadMemory(b, r->raw, sizeof(r->raw)); }

bool InPool(void* mgr, const void* b) {
    const char* pool = Rd<const char*>(mgr, kPool);
    const auto n = Rd<std::int32_t>(mgr, kPoolCount);
    const char* p = static_cast<const char*>(b);
    return pool && n > 0 && p >= pool && p < pool + std::size_t(n) * kStride && (p - pool) % kStride == 0;
}

// The record with this id, or null: the game's own find-by-id (0x11CABB0) without its lock: pool index = id >> 41,
// state not 0 (free) or 3, the id still there. Under the manager lock.
void* ById(void* mgr, std::uint64_t id) {
    if (id == ~0ull || !id) return nullptr;
    const char* pool = Rd<const char*>(mgr, kPool);
    const auto n = Rd<std::int32_t>(mgr, kPoolCount);
    const std::uint64_t index = (id >> 41) & 0x7FFF;
    if (!pool || n <= 0 || index >= std::uint64_t(n)) return nullptr;
    char* b = const_cast<char*>(pool) + index * kStride;
    const auto state = Rd<std::uint8_t>(b, kState);
    if (state == 0 || state == 3 || Rd<std::uint64_t>(b, kId) != id) return nullptr;
    return b;
}

// Shareable(B) (spec "Data"): a loose piece on the ground, not deleted or a display copy, of a kind that is shared.
// `in_slot`: the truck slot it may be in (ShareableOnBed).
// The parcel of the second order while its cargo is split (orders::ShareFirstCargo), or 0: each player keeps the gear made with it.
std::uint64_t g_first_parcel = 0;
bool Shareable(void* mgr, const void* b, const Rec& r, std::uint32_t* name, const void* in_slot = nullptr) {
    if (posts::PendingPlacement(r.At<std::uint64_t>(kId))) return false;
    // Lost cargo (E8 bits 5 and 12) is shared too (owner, 2026-12-12: "lets not hide lost cargo or quest cargo"): one
    // piece for everyone, the host's. It is never stashed (the Detach out of the stash would consume it): the host
    // hides a piece a guest takes where it lies, and the guest deletes its mirror when the host's leaves the floor.
    if ((!in_slot && r.At<std::uint8_t>(kState) != 1) || r.At<void*>(kSlot) != in_slot || (r.At<std::uint32_t>(kFlags) & 0xA) ||
        r.At<std::uint64_t>(kId) == ~0ull || (r.At<std::uint32_t>(kFlags2) & kNotShared2))
        return false;
    // A shared order's piece (order_cargo=1): every game has its own copy, moved by sharedcargo.cpp, never this floor.
    if (const auto link = r.At<std::uint64_t>(kMission); link && orders::OrderCargoOn() && orders::IsShared(link & kLinkMask))
        return false;
    const void* item = r.At<const void*>(kItem);
    if (!item || !InPool(mgr, b)) return false;
    const auto n = Rd<std::uint32_t>(item, kItemName);
    for (std::uint32_t never : kNeverShared)
        if (n == never) return false;
    // Yours until you have carried it; put down after that, it is on everyone's floor like any other cargo.
    if (!in_slot && IsFirstGear(n, r.At<std::uint64_t>(kId), g_first_parcel) && !storage::WasCarried(b)) return false;
    if (name) *name = n;
    return true;
}

// ---- Cargo on a truck's bed (docs/re/vehicles.md, "Cargo on the bed, shared") ----
// A bike's bed is taken as a truck's (docs/re/vehicles.md, "Cargo on bikes"), in the dev edition only: not run in the game yet.
constexpr std::uint8_t kBikeKind = 5, kTruckKind = 6, kBedSlotType = 0;  // EDSBaggageCarrierType Bike, Truck; EDSBaggageSlotType Default
constexpr double kBedNearM = 6;         // a truck stands within this of where the other game has it
std::vector<vehicleprobe::Bed> g_beds;  // the trucks and bikes here, read each frame before the lock
bool OnBed(const void* slot) {
    const auto kind = slot && Rd<std::uint8_t>(slot, 0) == kBedSlotType ? Rd<std::uint8_t>(Rd<void*>(slot, 8), 0x10) : 0;
    return kind == kTruckKind || (kDevTools && kind == kBikeKind);
}
// `node` is the carrier `root` or hangs under it (node +0x48 count, +0x50 list, as cargo.cpp's AddNode).
bool PartOf(const void* node, const void* root, int depth = 0) {
    if (!node || !root || depth > 4) return false;
    if (node == root) return true;
    const auto n = Rd<std::int32_t>(root, 0x48);
    const void* const* children = Rd<const void* const*>(root, 0x50);
    for (std::int32_t i = 0; children && i < n && i < 64; ++i)
        if (PartOf(node, Rd<const void*>(children, std::size_t(i) * 8), depth + 1)) return true;
    return false;
}
const vehicleprobe::Bed* BedOf(const void* node) {
    const auto it = std::find_if(g_beds.begin(), g_beds.end(), [&](const auto& bed) { return PartOf(node, bed.node); });
    return it == g_beds.end() ? nullptr : &*it;
}
const vehicleprobe::Bed* BedNear(const double pos[3], bool copies, bool bike) {
    const vehicleprobe::Bed* best = nullptr;
    double best_m = kBedNearM;
    for (const auto& bed : g_beds)
        if (const double d = Distance(bed.pos, pos); d <= best_m && bed.bike == bike && (copies || !bed.copy)) best = &bed, best_m = d;
    return best;
}
// For the log: a truck's own number in the baggage manager (node +0x20). Whether it is the same in both games is not known yet.
unsigned BedId(const void* node) { return Rd<std::uint32_t>(node, 0x20); }
bool CopiedCargo(const void* item);
// On a bed, and one the players share: parcels and materials. The game puts the weapons and tools you carry on the truck by itself when
// you get in, and gives them back when you get out: those stay yours. Lost cargo of two flags is used up by taking it out of a slot.
bool ShareableOnBed(void* mgr, const void* b, const Rec& r, std::uint32_t* name) {
    void* const slot = r.At<void*>(kSlot);
    return OnBed(slot) && r.At<std::uint8_t>(kState) != 0 && r.At<std::uint8_t>(kState) != 3 &&
           (r.At<std::uint32_t>(kFlags) & kConsumedOnDetach) != kConsumedOnDetach && CopiedCargo(r.At<const void*>(kItem)) &&
           Shareable(mgr, b, r, name, slot);
}

void* EntityOf(const void* b);
// Why a record is not Shareable, for the refusal line (2026-12-11 test: four pieces a guest had dropped back were
// refused at its next take as "no longer a loose piece", and stayed on the host's floor). Game thread only.
const char* NotLooseWhy(void* mgr, std::uint64_t id) {
    static char buf[200];
    void* b = ById(mgr, id);
    Rec r;
    if (!b) return " (no longer a loose piece here: no live record with this id)";
    if (!ReadRec(b, &r)) return " (no longer a loose piece here: its record could not be read)";
    const void* item = r.At<const void*>(kItem);
    std::snprintf(buf, sizeof(buf),
                  " (no longer a loose piece here: state %u, slot %p, flags %08X, flags2 %08X, item %p, name %08X, %s, "
                  "entity %p%s)",
                  r.At<std::uint8_t>(kState), r.At<void*>(kSlot), r.At<std::uint32_t>(kFlags), r.At<std::uint32_t>(kFlags2),
                  item, item ? Rd<std::uint32_t>(item, kItemName) : 0u, InPool(mgr, b) ? "in the pool" : "NOT in the pool",
                  r.At<void*>(kEntity), EntityOf(b) && game::EntityHiddenOverride(EntityOf(b)) ? ", hidden" : "");
    return buf;
}

WorldTransform TransformOf(const Rec& r) {
    WorldTransform t;
    std::memcpy(&t, r.raw + kTransform, sizeof(t));
    return t;
}
WorldTransform TransformOf(const net::FloorPlace& p) {
    WorldTransform t{};
    for (int i = 0; i < 3; ++i) t.pos[i] = p.pos[i];
    for (int i = 0; i < 9; ++i) t.rot[i] = p.rot[i];
    return t;
}
net::FloorPlace PlaceOf(const Rec& r) {
    net::FloorPlace p;
    const WorldTransform t = TransformOf(r);
    for (int i = 0; i < 3; ++i) p.pos[i] = t.pos[i];
    for (int i = 0; i < 9; ++i) p.rot[i] = t.rot[i];
    p.case_life = r.At<float>(kCase), p.contents_life = r.At<float>(kContents), p.amount = r.At<float>(kAmount);
    p.v90 = r.At<std::uint32_t>(0x90);
    for (int i = 0; i < 3; ++i) p.v94[i] = r.At<std::uint8_t>(0x94 + i);
    if (void* block = r.At<void*>(0xD0)) p.has_block = game::ReadMemory(block, p.block, sizeof(p.block));
    if (!p.has_block) std::memset(p.block, 0, sizeof(p.block));
    return p;
}

std::vector<void*> LiveList(void* mgr) {
    std::vector<void*> out;
    const auto n = Rd<std::int32_t>(mgr, kLiveCount);
    void* const* list = Rd<void* const*>(mgr, kLiveList);
    if (!list || n <= 0 || n > 0x10000) return out;
    out.resize(std::size_t(n));
    if (!game::ReadMemory(list, out.data(), out.size() * 8)) out.clear();
    return out;
}

// The records on a truck's bed. Those in a slot are in either of the manager's lists.
std::vector<std::uint64_t> BedRecords(void* mgr) {
    std::vector<std::uint64_t> out;
    if (g_beds.empty()) return out;
    for (const std::size_t offset : {kLiveCount, std::size_t{0x80}}) {
        const auto n = Rd<std::int32_t>(mgr, offset);
        void* const* list = Rd<void* const*>(mgr, offset + 8);
        for (std::int32_t i = 0; list && i < n && i < 0x8000; ++i) {
            const void* b = Rd<const void*>(list, std::size_t(i) * 8);
            void* const slot = b ? Rd<void*>(b, kSlot) : nullptr;
            if (OnBed(slot) && BedOf(Rd<void*>(slot, 8))) out.push_back(Rd<std::uint64_t>(b, kId));
            // Whether a bike keeps its cargo in the kind of slot a truck does is not read yet: say so either way.
            if (kDevTools && slot && Rd<std::uint8_t>(Rd<void*>(slot, 8), 0x10) == kBikeKind)
                selfcheck::Auto("bike-bed", OnBed(slot) && BedOf(Rd<void*>(slot, 8)), "cargo on a bike is in a slot of type %u, %s", Rd<std::uint8_t>(slot, 0),
                                !OnBed(slot) ? "not shared: another type than a truck's" : BedOf(Rd<void*>(slot, 8)) ? "as on a truck" : "on a bike that is not found");
        }
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

// Onto that truck or bike. A bike may have more than one place for cargo: the next is tried when the first takes nothing.
bool OntoBed(void* b, const vehicleprobe::Bed& bed, std::string* what) {
    if (MovePiece(b, PieceMove::onto, nullptr, bed.node, what, kBedSlotType)) return true;
    if (!bed.bike) return false;
    std::vector<void*> slots;
    const auto add = [&](const auto& self, const void* node, int depth) -> void {
        const auto n = Rd<std::int32_t>(node, 0x28), below = Rd<std::int32_t>(node, 0x48);
        char* const list = Rd<char*>(node, 0x30);
        for (std::int32_t i = 0; list && i < n && i < 64; ++i)
            if (char* const slot = list + std::size_t(i) * 0x1D0; OnBed(slot)) slots.push_back(slot);
        const void* const* children = Rd<const void* const*>(node, 0x50);
        for (std::int32_t i = 0; children && depth < 4 && i < below && i < 64; ++i) self(self, Rd<const void*>(children, std::size_t(i) * 8), depth + 1);
    };
    add(add, bed.node, 0);
    for (std::size_t i = 1; i < slots.size() && !Rd<void*>(b, kSlot); ++i) {
        CallMoveInto(slots[i], b);
        if (Rd<void*>(b, kSlot) == slots[i]) return *what += "; there in place " + std::to_string(i + 1), true;
    }
    return false;
}

double Dist(const double a[3], const double b[3]) { return Distance(a, b); }

// ---- State shared by both roles ----
enum class Role { none, host, guest };
Role g_role = Role::none;
MissionLedger g_host_receipts, g_guest_receipts;
bool g_receipts_enabled = false;
std::wstring g_guest_receipts_file;
ULONGLONG g_retry_receipts = 0;

// Run after releasing the engine lock. Flush before sending a claim or
// advertising a grant. A failed write retains the in-memory receipt.
void FlushReceipts(ULONGLONG now) {
    if (!g_receipts_enabled || now < g_retry_receipts) return;
    if (!g_host_receipts.Flush() || !g_guest_receipts.Flush()) {
        LOG("[floor] ownership file write failed: retrying in 5 s, restart recovery not guaranteed");
        g_retry_receipts = now + 5000;
    }
}
bool g_active = false;          // floor state belongs to connection g_conn
std::uint32_t g_conn = 0;
std::uint32_t g_world = 0;      // host: the world it began in
void* g_mgr = nullptr;          // the manager and local entity of the last ready frame: a change is a load
void* g_entity = nullptr;
bool g_need_settle = true;      // a load (or the first frame) since floor work last ran
ULONGLONG g_settle_until = 0;
bool g_first_poll_after_load = true;  // a record missing now was wiped by the load, not delivered (no GONE); cleared
                                      // at the end of each locked pass
bool g_stash_cached = false;    // per load (spec "Stash slot")
void* g_stash_node = nullptr;
void* g_stash_slot = nullptr;
bool g_start_logged = false;
net::Pose g_partner;            // guest: the host's newest pose with a character
bool g_have_partner = false;
double g_me[3] = {};            // the local player's position this frame
int g_lock_tries = 0, g_lock_busy = 0;
ULONGLONG g_lock_log_ms = 0;

const char* RoleName() { return g_role == Role::host ? "host" : "guest"; }

void Fwd(const net::Pose& p, double out[3]) {  // rotation columns: right, forward, up (docs/link-protocol.md)
    for (int i = 0; i < 3; ++i) out[i] = p.rot[3 + i];
}

// Under the lock: the Warehouse node (kind 17) found by walking the manager's node list (never 0x11D12F0, which reads
// index -1 when the kind is missing), then its slot 63, cached per load.
bool g_stash_logged = false;  // per load
void CacheStash(void* mgr) {
    if (g_stash_cached) return;
    g_stash_node = g_stash_slot = nullptr;
    const auto n = Rd<std::int32_t>(mgr, kNodeCount);
    void* const* list = Rd<void* const*>(mgr, kNodeList);
    for (std::int32_t i = 0; list && i < n && i < 4096; ++i) {
        void* node = Rd<void*>(list, std::size_t(i) * 8);
        if (node && Rd<std::uint8_t>(node, 0x10) == kStashKind) {
            g_stash_node = node;
            break;
        }
    }
    if (g_stash_node) g_stash_slot = CallSlotByType(g_stash_node, kStashSlotType);
    g_stash_cached = g_stash_slot != nullptr;  // not found (the node list may not be filled yet): looked for again
    if (g_stash_logged && !g_stash_slot) return;
    g_stash_logged = true;
    LOG("[floor] start as %s: free indices %d, category 0 used %u / cap %u, stash node %p slot %p%s", RoleName(),
        Rd<std::int32_t>(mgr, kFreeIndices), Rd<std::uint16_t>(mgr, kQuotaUsed), Rd<std::uint16_t>(mgr, kQuotaCap),
        g_stash_node, g_stash_slot, g_stash_slot ? "" : " (no stash: nothing is put away)");
}

// ---- The save view (spec (8)): the save writer (any thread) calls 0x1178570 per record; after it, the OUTPUT copy
// only is rewritten (the game's memory is never changed):
//   ground: a record put away in the stash is written as a ground piece at the spot it would be given back (the
//     host: a record the guest holds; the guest: its own piece put away while the host's was off the floor). The
//     values are what the serializer writes for a record in no slot (B+0x98 == 0) [R 0x1178766..0x1178788].
//   drop: the guest, a mirror it made for a host piece and does not carry: written as a free pool slot (state 0, no
//     id), so the guest's save does not keep a copy of the host's cargo (issue #2). [I] that the loader skips it:
//     the solo-load check in the spec, question 2.
bool g_save_view = false;  // the hook is in
using SaveRecordFn = void(__fastcall*)(void* out, const void* b);
SaveRecordFn g_save_record = nullptr;
SRWLOCK g_view_lock = SRWLOCK_INIT;
struct ViewEntry {
    std::uint64_t id;
    WorldTransform ground;
    bool drop = false;
    std::uint64_t recovery_link = 0;
    bool recover = recovery_link != 0;  // written as a ground piece even from a body's slot
};
std::unordered_map<const void*, ViewEntry> g_view;  // under g_view_lock
std::atomic<int> g_view_rewrites{0};
std::atomic<int> g_body_records_left_out{0};

// Writes the OUTPUT copy as a free pool slot (state 0, no id): the loader makes nothing from it.
void WriteFreeSlot(char* o) {
    const std::uint8_t free_state = 0;
    const std::uint64_t no_id = ~0ull;
    std::memcpy(o + 0x171, &free_state, 1);
    std::memcpy(o + 0xD0, &no_id, 8);
}

void __fastcall SaveRecordDetour(void* out, const void* b) {
    g_save_record(out, b);
    // A copy's own cargo (its worn boots, the display copies on it): it sits in one of the body's nodes, whose id
    // carries the body bit (baggage.cpp). Saved, it came back on the ground at every load, where no such node exists:
    // the guest's "endless boots" (2026-12-11; the host's world had four boots pairs from earlier saves).
    std::uint32_t node_id = 0;
    std::memcpy(&node_id, static_cast<const char*>(out) + 0x110, 4);
    AcquireSRWLockShared(&g_view_lock);
    const auto it = g_view.find(b);
    const bool mine = it != g_view.end();
    ViewEntry v{};
    if (mine) v = it->second;
    ReleaseSRWLockShared(&g_view_lock);
    const bool body = node_id != ~0u && bodies::IsBodyId(node_id);
    if (mine && v.recover &&
        RecoverMission({static_cast<char*>(out), 0x172},
                       std::span<const char, 64>(reinterpret_cast<const char*>(&v.ground), 64),
                       v.id, Rd<std::uint64_t>(b, kId), v.recovery_link, Rd<std::uint64_t>(b, kMission),
                       Rd<std::uint32_t>(b, kFlags), body)) {
        ++g_view_rewrites;
        return;
    }
    if (body) {
        WriteFreeSlot(static_cast<char*>(out));
        ++g_body_records_left_out;
        return;
    }
    if (posts::NotInSave(Rd<std::uint64_t>(b, kId), node_id, Rd<std::uint32_t>(out, 0x118))) {
        WriteFreeSlot(static_cast<char*>(out));
        ++g_view_rewrites;
        return;
    }
    if (!mine || v.recover || Rd<std::uint64_t>(b, kId) != v.id) return;
    char* o = static_cast<char*>(out);
    ++g_view_rewrites;
    if (v.drop) {
        WriteFreeSlot(o);
        return;
    }
    std::memcpy(o, &v.ground, sizeof(v.ground));
    const std::uint64_t none64 = ~0ull;
    const std::uint32_t none32 = ~0u;
    const std::uint16_t zero16 = 0;
    std::memcpy(o + 0x110, &none64, 8);  // node id
    std::memcpy(o + 0xE0, &none64, 8);   // node+0x18
    std::memcpy(o + 0x118, &none32, 4);  // slot type
    std::memcpy(o + 0x142, &zero16, 2);
}

// Probe (2026-12-11, issue #38: a drained repair spray shows 150 uses again once it crosses the floor). The floor sends
// case, contents and amount; the save writer 0x1178570 also keeps +0x90, +0x94..+0x96, +0xDC, +0xB0, +0xB8 and the
// +0xD0 block (bytes 0..5, u16 at 6..0x1C) per record, and none of them crosses. Logged for one piece at each hand-over
// (a guest's new drop, the host's piece a guest takes, the mirror made for it), so a drained and a full piece of one
// kind show which field holds the uses left.
void ProbeSavedFields(const void* b, const char* what) {
    static int s_dumps = 0;
    if (!b || s_dumps >= 60) return;
    ++s_dumps;
    const char* r = static_cast<const char*>(b);
    std::uint8_t blk[0x1E] = {};
    void* block = nullptr;
    game::ReadMemory(r + 0xD0, &block, 8);
    const bool have_block = block && game::ReadMemory(block, blk, sizeof(blk));
    char bl[0x1E * 3 + 1] = "none";
    if (have_block)
        for (int i = 0; i < 0x1E; ++i) std::snprintf(bl + i * 3, 4, "%02X ", blk[i]);
    void* entity = nullptr;
    game::ReadMemory(r + 0xF8, &entity, 8);
    // A carried tool's entity+0x238 went 7 -> 6 while used (2026-12-11 guest trace). The weapon-style counters
    // (docs/re/other-mods.md: clip at +0x2F8, written from +0x624 at 0x201CFA1; +0x2F0 the slot) too.
    std::int32_t uses = -1, slot_i = -1, clip = -1, c624 = -1, c628 = -1;
    if (entity) {
        const char* e = static_cast<const char*>(entity);
        game::ReadMemory(e + 0x238, &uses, 4), game::ReadMemory(e + 0x2F0, &slot_i, 4);
        game::ReadMemory(e + 0x2F8, &clip, 4), game::ReadMemory(e + 0x624, &c624, 4);
        game::ReadMemory(e + 0x628, &c628, 4);
    }
    std::uint32_t name = 0;
    void* item = nullptr;
    game::ReadMemory(r + 0x38, &item, 8);
    if (item) game::ReadMemory(static_cast<const char*>(item) + 0x44, &name, 4);
    LOG("[floor]   probe, %s %llX (name %08X): case %.1f contents %.1f amount %.1f | +90 %08X +94 %02X %02X %02X +DC %08X "
        "+B0 %016llX +B8 %016llX | entity +238 %d +2F0 %d +2F8 %d +624 %d +628 %d | block +D0: %s",
        what, static_cast<unsigned long long>(Rd<std::uint64_t>(b, 0x18)), name, Rd<float>(b, 0x84), Rd<float>(b, 0x88),
        Rd<float>(b, 0x8C), Rd<std::uint32_t>(b, 0x90), Rd<std::uint8_t>(b, 0x94), Rd<std::uint8_t>(b, 0x95),
        Rd<std::uint8_t>(b, 0x96), Rd<std::uint32_t>(b, 0xDC), static_cast<unsigned long long>(Rd<std::uint64_t>(b, 0xB0)),
        static_cast<unsigned long long>(Rd<std::uint64_t>(b, 0xB8)), uses, slot_i, clip, c624, c628, bl);
}

// ---- Host ----
struct HostPiece {
    void* b = nullptr;
    std::uint32_t name = 0;
    bool mission = false;
    std::uint64_t link = 0;  // B+0x28 (net::GroundEntry::link)
    net::FloorPlace place;
    double dist = 0;  // to the snapshot centre
    Presence presence;
    bool here = false;  // seen this poll
    bool guest_placed = false;  // this view's guest put it here (DROP): its position is that guest's (kGroundGuestPlaced)
    bool bed = false;           // on a truck of yours (net::GroundOnBed)
    bool bike = false;          // or a bike
};
HeldIdentity IdentityOf(void* b) {
    if (!b || (Rd<std::uint32_t>(b, kFlags) & 8)) return {};
    return {Rd<std::uint64_t>(b, kId), Rd<std::uint32_t>(Rd<void*>(b, kItem), kItemName),
            Rd<std::uint64_t>(b, kMission)};
}

struct Followup {
    void* b;
    std::uint64_t id;
    ULONGLONG due;
    const char* what;
};
// The shared floor for every guest (docs/three-player.md, "Shared floor for every guest"): one view of the host's
// floor per served guest slot, centred on that guest, with its own presence debounce, answers and claims. Each guest
// behaves exactly like the one floor guest of before.
struct GuestView {
    bool served = false;
    std::uint32_t conn = 0;  // session::FloorGuestConnection(slot) when this view started
    double center[3] = {};
    std::unordered_map<std::uint64_t, HostPiece> ground;
    ClaimLedger ledger;
    std::vector<net::FloorClaim> claims_in;
    int polls = 0;  // since the view started (or the last load): its snapshot is published from the second poll on
};
GuestView g_views[4];  // slots 1..3
std::vector<std::uint64_t> g_bed_ids;  // what is on your trucks, looked for every 250 ms
ULONGLONG g_bed_ids_ms = 0;
std::unordered_map<const void*, BedPlace> g_bed_places;  // by the truck's carrier node
struct GuestPose {
    net::Pose pose;
    bool have = false;
};
GuestPose g_guest_pose[4];  // each guest's newest pose with a character (slots 1..3)
std::unordered_map<std::uint64_t, Held> g_held;  // every guest's held records: a record is in the stash once
std::vector<Followup> g_followups;
std::vector<std::uint64_t> g_host_deletes;
// Host pieces to take off a guest's body (real cargo on the body): done without the lock (HostBodies).
struct OffBody {
    std::uint64_t id;
    PieceMove how;
    bool have_t;
    WorldTransform t;
    bool then_delete;
    const char* why;
    void* expected_slot;
    ViewEntry recovery{};
};
std::vector<OffBody> g_off_body;
struct LeftPiece {  // of a guest who left, on the ground here since this frame
    std::uint64_t id;
    int owner;
    double at[3];
};
std::vector<LeftPiece> g_left_pieces;
struct HostHandIn {
    int slot;
    std::uint64_t id;
    std::uint32_t terminal;
    ULONGLONG since;
    const char* waiting = nullptr;  // the last wait reason logged
    void* on_slot = nullptr;  // the guest body's slot it was in (real cargo on the body), null: hidden on the floor
    ViewEntry recovery{};
};
std::vector<HostHandIn> g_host_handins;  // mission pieces a guest handed in: handed in here too (HostHandIns)  // held records a guest used up (GONE): deleted after the unlock
// DELIVER: a guest at a terminal with your order pieces on its body (HostAsks).
struct HostAsk {
    int slot;
    std::uint32_t terminal;
    ULONGLONG since;
    std::uint64_t on_bed = 0;       // a piece on the truck beside it: what lies on that truck counts too
    const char* waiting = nullptr;  // the last wait reason logged
};
std::vector<HostAsk> g_host_asks;
// Mission pieces a guest used up (GONE): kept hidden where they lie and out of every snapshot (the order can still
// find the id). Kept across connections. A load reads the records again from the save: they go to g_left until they are back.
std::unordered_map<std::uint64_t, Held> g_used_up;
// Pieces a guest used up while the host's record was not in its world (PutAwayOnReturn, a load). Kept across
// connections and loads, until the record returns or the title screen.
std::unordered_map<std::uint64_t, Held> g_left;
// NEW_DROP: a guest's own piece it put down, made in this world after the unlock (Request takes the lock itself).
struct HostCreate {
    int slot;
    net::FloorClaim claim;
    Dropper who;
    int tries = 0;
};
std::vector<HostCreate> g_host_creates;
// The local player's carried record ids (Tick, outside the lock; then the locked pass): the guest's own drops
// (NEW_DROP), the host's own drops (owners).
std::vector<std::uint64_t> g_carried_now, g_carried_prev;
// Session history follows the full host record ID, independent of the current carrier.
std::unordered_map<std::uint64_t, DropHistory> g_owner;
std::unordered_map<std::uint64_t, std::array<double, 3>> g_loose_ids;  // with where they lie
Dropper g_porters[4];  // sampled before taking the baggage lock
struct LeftCarriers {
    std::uint64_t id;
    ULONGLONG since;
};
std::vector<LeftCarriers> g_host_left;  // ids that left the host's carriers, until they lie loose (at most 10 s)
// The host's own drops (context L): a record that left its carriers is the host's once it lies loose.
void HostOwners(void* mgr, ULONGLONG now) {
    if (g_first_poll_after_load) {  // a load: what was carried before means nothing now
        g_host_left.clear();
        g_carried_prev = g_carried_now;
        return;
    }
    for (std::uint64_t id : g_carried_prev)
        if (std::find(g_carried_now.begin(), g_carried_now.end(), id) == g_carried_now.end() && g_host_left.size() < 64)
            g_host_left.push_back({id, now});
    g_carried_prev = g_carried_now;
    for (auto it = g_host_left.begin(); it != g_host_left.end();) {
        void* b = ById(mgr, it->id);
        if (g_held.count(it->id) || g_used_up.count(it->id)) {
            it = g_host_left.erase(it);
        } else if (b && !Rd<void*>(b, kSlot) && Rd<std::uint8_t>(b, kState) == 1) {
            g_owner[it->id].Dropped(g_porters[0]);
            it = g_host_left.erase(it);
        } else if (!b || now - it->since > 10000) {
            it = g_host_left.erase(it);
        } else {
            ++it;
        }
    }
}
unsigned g_views_anew = 0;  // GuestLoadsWorld: a bit per guest
int g_restore_owner = 0;  // HostRestore: whose held records are left with their guest (0: everyone's)

int HolderOf(std::uint64_t id) {
    const auto it = g_held.find(id);
    return it == g_held.end() ? 0 : it->second.owner;
}
// " (held by guest N)", for a claim's log line (used before the next call).
const char* HeldByText(int holder) {
    static char s[32];
    std::snprintf(s, sizeof(s), " (held by guest %d)", holder);
    return s;
}

const char* OpName(net::ClaimOp op) {
    switch (op) {
    case net::ClaimOp::take: return "take";
    case net::ClaimOp::drop: return "drop";
    case net::ClaimOp::settle: return "settle";
    case net::ClaimOp::new_drop: return "new drop";
    case net::ClaimOp::gone: return "gone";
    case net::ClaimOp::wear: return "wear";
    case net::ClaimOp::store: return "store";
    case net::ClaimOp::deliver: return "deliver";
    case net::ClaimOp::load: return "load";
    }
    return "?";
}
const char* ResultName(net::ClaimResult r) {
    return r == net::ClaimResult::ok ? "ok" : r == net::ClaimResult::refused ? "refused" : "stale";
}

void LogPlace(const char* what, std::uint64_t id, void* b) {
    Rec r;
    if (!ReadRec(b, &r)) return;
    const WorldTransform t = TransformOf(r);
    void* entity = r.At<void*>(kEntity);
    // The entity's own world transform: [B+0xF8] - 0x20 is the entity, its transform at +0xE8 (what the physics sync
    // 0x11C7B20 reads, spec (2)). A guarded plain read: never the engine's getter on a link that may be stale.
    WorldTransform et{};
    const bool have_et = entity && game::ReadMemory(static_cast<char*>(entity) - 0x20 + 0xE8, &et, sizeof(et)) &&
                         std::isfinite(et.pos[0]) && std::isfinite(et.pos[1]) && std::isfinite(et.pos[2]);
    LOG("[floor] %s %llX (B %p): slot %p, state %u, entity %p%s, pos %.2f %.2f %.2f", what,
        static_cast<unsigned long long>(id), b, r.At<void*>(kSlot), r.At<std::uint8_t>(kState), entity,
        have_et ? "" : " (no transform)", t.pos[0], t.pos[1], t.pos[2]);
    if (have_et) LOG("[floor]   its entity at %.2f %.2f %.2f", et.pos[0], et.pos[1], et.pos[2]);
}

// The checks 1 s after a stash or unstash (spec "unresolved" 1): where the record and its entity are; an unstashed
// piece with no entity gets one (0x122AB30), as the display copies do.
void RunFollowups(void* mgr, ULONGLONG now) {
    for (std::size_t i = 0; i < g_followups.size();) {
        Followup& f = g_followups[i];
        if (now < f.due) {
            ++i;
            continue;
        }
        if (void* b = ById(mgr, f.id); b == f.b) {
            char what[48];
            std::snprintf(what, sizeof(what), "%s, 1 s later:", f.what);
            LogPlace(what, f.id, b);
            if (!std::strcmp(f.what, "unstashed") && !Rd<void*>(b, kEntity)) {
                if (Get().baggage_make_entity && Rd<std::int32_t>(mgr, kNoEntities) == 0) {
                    CallMakeEntity(b);
                    LOG("[floor] unstashed %llX had no entity: made one (entity now %p)",
                        static_cast<unsigned long long>(f.id), Rd<void*>(b, kEntity));
                } else {
                    LOG("[floor] unstashed %llX has no entity, and none can be made now",
                        static_cast<unsigned long long>(f.id));
                }
            }
        } else {
            LOG("[floor] %s %llX, 1 s later: the record is gone", f.what, static_cast<unsigned long long>(f.id));
        }
        g_followups.erase(g_followups.begin() + static_cast<std::ptrdiff_t>(i));
    }
}

// Puts a record away in this world's slot 63 (spec (3)); context L. True if it is there after.
bool Stash(std::uint64_t id, void* b, const char* who) {
    Rec before;
    ReadRec(b, &before);
    const std::uint8_t r = CallMoveInto(g_stash_slot, b);
    Rec after;
    ReadRec(b, &after);
    const WorldTransform t0 = TransformOf(before), t1 = TransformOf(after);
    const bool ok = after.At<void*>(kSlot) == g_stash_slot;
    LOG("[floor] stashed %llX (%s, B %p): MoveInto -> %u, %s; entity %p -> %p, pos %.2f %.2f %.2f -> %.2f %.2f %.2f",
        static_cast<unsigned long long>(id), who, b, r, ok ? "in the stash" : "NOT in the stash",
        before.At<void*>(kEntity), after.At<void*>(kEntity), t0.pos[0], t0.pos[1], t0.pos[2], t1.pos[0], t1.pos[1],
        t1.pos[2]);
    g_followups.push_back({b, id, GetTickCount64() + 1000, "stashed"});
    return ok;
}

// The entity makes noted under the lock (CallMakeEntity), done now that it is let go: only for a record still there,
// loose, and still without one.
void MakeLater(void* mgr, ULONGLONG) {
    std::vector<std::uint64_t> ids;
    ids.swap(g_make_later);
    for (const std::uint64_t id : ids) {
        void* b = ById(mgr, id);
        if (!b || Rd<void*>(b, kSlot) || Rd<void*>(b, kEntity) || Rd<std::int32_t>(mgr, kNoEntities) != 0) continue;
        MakeEntityNow(b);
        LOG("[floor] %llX: its entity made after the manager lock was let go (entity now %p)",
            static_cast<unsigned long long>(id), Rd<void*>(b, kEntity));
    }
}

// Takes a record out of slot 63 onto the ground at `t`; context L. True if it is loose after.
bool Unstash(std::uint64_t id, void* b, const WorldTransform& t, const char* who) {
    const auto flags = Rd<std::uint32_t>(b, kFlags);
    if ((flags & kConsumedOnDetach) == kConsumedOnDetach) {  // the detach would consume it (0x1187094)
        LOG("[floor] unstash %llX (%s): flags %08X would consume it: left in the stash",
            static_cast<unsigned long long>(id), who, flags);
        return false;
    }
    Rec before;
    ReadRec(b, &before);
    const std::uint8_t r = CallDetach(g_stash_slot, b);
    const bool loose = !Rd<void*>(b, kSlot);
    if (loose) CallSetTransform(b, &t);
    if (loose && !Rd<void*>(b, kEntity) && Get().baggage_make_entity && Rd<std::int32_t>(g_mgr, kNoEntities) == 0) {
        CallMakeEntity(b);  // a piece put back with no entity would stay invisible (spec "unresolved" 1)
        LOG("[floor] unstashed %llX had no entity: made one (entity now %p)", static_cast<unsigned long long>(id),
            Rd<void*>(b, kEntity));
    }
    Rec after;
    ReadRec(b, &after);
    const WorldTransform t0 = TransformOf(before), t1 = TransformOf(after);
    LOG("[floor] unstashed %llX (%s, B %p): Detach -> %u, %s; entity %p -> %p, pos %.2f %.2f %.2f -> %.2f %.2f %.2f",
        static_cast<unsigned long long>(id), who, b, r, loose ? "on the ground" : "STILL IN A SLOT",
        before.At<void*>(kEntity), after.At<void*>(kEntity), t0.pos[0], t0.pos[1], t0.pos[2], t1.pos[0], t1.pos[1],
        t1.pos[2]);
    g_followups.push_back({b, id, GetTickCount64() + 1000, "unstashed"});
    return loose;
}

// A record a guest holds stays where it lies on the host's floor, hidden (2026-12-10). It used to be stashed in slot
// 63, but that slot is the game's delete bin: only the delete functions use it (spec (3)), and a player-dropped record
// put there was freed within a frame (every stash in the logs: "the record is gone" 1 s later; the guest's drop then
// had nothing to put back, and the piece vanished). Its entity ([B+0xF8] - 0x20) gets the hidden override
// (game::SetEntityHidden), checked again at every poll (a record far away gets a new entity when the host comes
// near). The record stays loose: every poll leaves the held ones out of the snapshots, and the save view writes it
// where it would be given back. Context L.
//
// Hidden is not enough: the host still saw the piece's name label on the ground and could pick the invisible piece
// up (2026-12-10 21:38 test). Both come from the world's spatial index (mgr+0x242D0), which nearly every nearby-cargo
// query uses (flag bit 0 of the range query 0x11CE200, the pick-up search included), so a held record is also taken
// out of it, as a carried one is. The removal 0x11CDA40 clears the record's handle (B+0x08 = 0) and does nothing
// without one; the re-index in the set-transform call does nothing without one either (0x2080300); the insert
// 0x11CD730 does not check it, so it is called only without one. A record in a slot is never put back in.
constexpr std::size_t kIndexHandle = 0x08;
using IndexFn = void(__fastcall*)(void* manager, void* b);
void SetIndexed(void* b, bool in) {
    void* mgr = g_mgr;  // the shared order cargo moves pieces without the shared floor on: the manager read here
    if (!mgr) game::ReadMemory(Get().baggage_manager, &mgr, 8);
    if ((Rd<std::uint64_t>(b, kIndexHandle) != 0) == in || !mgr) return;
    if (in && (Rd<void*>(b, kSlot) || Rd<std::uint8_t>(b, kState) != 1)) return;
    void* fn = in ? Get().baggage_release : Get().baggage_unindex;
    if (!fn) return;
    g_in_game_call = true;
    __try {
        reinterpret_cast<IndexFn>(fn)(mgr, b);
    } __except (EXCEPTION_CONTINUE_SEARCH) {
    }
    g_in_game_call = false;
}
void* EntityOf(const void* b) {
    char* e = Rd<char*>(b, kEntity);
    return e ? e - 0x20 : nullptr;
}
// A sticky gun has the piece, a hand's or a truck's: from the moment it sticks until it lies in a slot or is let go (docs/re/vehicle-combat.md).
// Its record says nothing of it: still loose, in no slot. The manager counts them (+0x24548), the entity's component has it at +0x320.
bool AnyCaught(const void* mgr) { return kDevTools && Rd<std::int32_t>(mgr, 0x24548) > 0; }
bool Caught(const void* mgr, const void* b) {
    void* e = AnyCaught(mgr) ? EntityOf(b) : nullptr;
    const void* c = e ? game::FindComponent(e, "DSRealizedBaggageComponent") : nullptr;
    return c && Rd<std::uint8_t>(c, 0x320) != 0;
}
constexpr ULONGLONG kLandMs = 1000;  // the game lets go of a piece and asks for its slot in one step (0x11BFFC8): the slot comes a little later
// The piece's entity and what is attached below it (first child +0x88, next sibling +0x90): a weapon case's gun and a
// blood bag's white case are entities of their own, and stayed on the host's ground when a guest took the piece
// (2026-12-11: the hidden override does not reach them).
void HideTree(void* e, bool hidden, int depth) {
    int n = 0;
    for (void* c = Rd<void*>(e, 0x88); c && depth < 6 && n < 128; c = Rd<void*>(c, 0x90), ++n) {
        game::SetEntityHidden(c, hidden);
        HideTree(c, hidden, depth + 1);
    }
}
bool HideRecord(void* b, bool hidden) {
    void* e = EntityOf(b);
    if (e && !game::SetEntityHidden(e, hidden)) return false;
    if (e) HideTree(e, hidden, 0);
    SetIndexed(b, !hidden);
    return true;
}
bool RecordHidden(const void* b) {
    const void* e = EntityOf(b);
    return (!e || game::EntityHiddenOverride(e)) &&
           (!Get().baggage_unindex || Rd<std::uint64_t>(b, kIndexHandle) == 0);
}
// Shows a held record again at `t` (a guest put it down, or left); context L.
void ShowHeld(std::uint64_t id, void* b, const WorldTransform& t, const char* who) {
    CallSetTransform(b, &t);
    if (!Rd<void*>(b, kEntity) && Get().baggage_make_entity && Rd<std::int32_t>(g_mgr, kNoEntities) == 0)
        CallMakeEntity(b);
    HideRecord(b, false);
    LOG("[floor] shown %llX again (%s, B %p) at %.2f %.2f %.2f, entity %p", static_cast<unsigned long long>(id), who, b,
        t.pos[0], t.pos[1], t.pos[2], Rd<void*>(b, kEntity));
}

void PublishSaveView();
WorldTransform RestoreSpot(const Held& h);

// The guest's wear on a piece it carried (spec, host DROP: +0x84 / +0x88 / +0x8C); context L. Negative values are
// left alone (the decoder already refused values that are not finite or huge).
void WriteSaved(void* b, const net::FloorPlace& p, const char* what);
void WriteLives(void* b, const net::FloorPlace& p) {
    char* r = static_cast<char*>(b);
    if (p.case_life >= 0) std::memcpy(r + kCase, &p.case_life, 4);
    if (p.contents_life >= 0) std::memcpy(r + kContents, &p.contents_life, 4);
    if (p.amount >= 0) std::memcpy(r + kAmount, &p.amount, 4);
    WriteSaved(b, p, "a guest put it down");
}

// The rest of the saved state (net::FloorPlace::block etc., 2026-12-11 "a drained spray shows 150 uses"): written
// onto a record made or given back for the other player's piece. The block is the record's own (a distinct
// allocation per record in every dump); a record without one is left without (logged): the game made it.
void WriteSaved(void* b, const net::FloorPlace& p, const char* what) {
    char* r = static_cast<char*>(b);
    std::memcpy(r + 0x90, &p.v90, 4);
    std::memcpy(r + 0x94, p.v94, 3);
    void* block = Rd<void*>(b, 0xD0);
    std::uint8_t before[net::FloorPlace::kBlock] = {};
    const bool had = block && game::ReadMemory(block, before, sizeof(before));
    bool wrote = false;
    if (p.has_block && had && std::memcmp(before, p.block, sizeof(before)) != 0)
        wrote = game::WriteMemory(block, p.block, sizeof(p.block));
    static int s_logs = 0;
    if ((wrote || p.has_block != had) && s_logs < 60) {
        ++s_logs;
        char a[net::FloorPlace::kBlock * 3 + 1] = "", z[net::FloorPlace::kBlock * 3 + 1] = "";
        for (std::size_t i = 0; i < sizeof(before); ++i) {
            std::snprintf(a + i * 3, 4, "%02X ", before[i]);
            std::snprintf(z + i * 3, 4, "%02X ", p.block[i]);
        }
        LOG("[floor] saved state onto %llX (%s): block %s%s | was %s | now %s",
            static_cast<unsigned long long>(Rd<std::uint64_t>(b, 0x18)), what,
            wrote ? "written" : p.has_block ? "sent but this record has none" : "here but none was sent",
            "", a, z);
    }
}

// DROP (spec, host step 6): guest `slot` put down a piece it held: out of the stash, onto the ground where it put it,
// with its wear. From now on its position is that guest's (kGroundGuestPlaced in its view) until someone takes it.
net::ClaimResult HostDrop(void* mgr, int slot, const net::FloorClaim& c, const char** why) {
    const int holder = HolderOf(c.host_id);
    if (!HolderOnly(holder, slot))
        return *why = holder ? HeldByText(holder) : " (not held by this guest)", net::ClaimResult::refused;
    const auto it = g_held.find(c.host_id);
    if (c.name != it->second.name) return *why = " (different item)", net::ClaimResult::refused;
    void* b = ById(mgr, c.host_id);
    if (!it->second.b || !b) {
        SuspendHeld(it->second);
        it->second.deferred_drop = c;
        PublishSaveView();
        return *why = " (drop reserved until original returns)", net::ClaimResult::ok;
    }
    const bool on_body = b && it->second.on_slot && Rd<void*>(b, kSlot) == it->second.on_slot;
    if (Rd<void*>(b, kSlot) && !on_body) {
        g_held.erase(it);
        PublishSaveView();
        return *why = " (the hidden record is gone or in a slot: forgotten)", net::ClaimResult::stale;
    }
    const GuestPose& gp = g_guest_pose[slot];
    WorldTransform t = TransformOf(c.place);
    if (!DropSpotNear(c.place.pos, gp.pose.pos, gp.have)) {
        LOG("[floor] guest %d's drop of %llX at %.1f %.1f %.1f is %.0f m from it (%.1f %.1f %.1f): put at its last spot "
            "instead", slot, static_cast<unsigned long long>(c.host_id), c.place.pos[0], c.place.pos[1], c.place.pos[2],
            Dist(c.place.pos, gp.pose.pos), gp.pose.pos[0], gp.pose.pos[1], gp.pose.pos[2]);
        t = RestoreSpot(it->second);
    }
    if (on_body)  // off the body where the guest put it, shown (HostBodies, this frame, without the lock)
        g_off_body.push_back({c.host_id, PieceMove::down, true, t, false, "a guest put it down", it->second.on_slot,
                              {c.host_id, t, false, it->second.link, true}});
    else
        ShowHeld(c.host_id, b, t, "a guest put it down");
    WriteLives(b, c.place);
    Rec r;
    GuestView& v = g_views[slot];
    HostPiece& p = v.ground[c.host_id];
    p.b = b, p.name = it->second.name, p.mission = it->second.mission, p.link = it->second.link;
    p.place = !on_body && ReadRec(b, &r) ? PlaceOf(r) : c.place;
    p.dist = Dist(p.place.pos, v.center);
    // In its snapshot at once: waiting for the 2-poll presence would leave the piece out of a snapshot or two, and the
    // guest would put its mirror away in the meantime. The other guests' views find it at their next polls.
    p.presence = Presence{}, p.presence.present = true;
    p.here = true;
    p.guest_placed = true;
    g_held.erase(it);
    PublishSaveView();  // no longer held: saved where it lies
    g_owner[c.host_id].Dropped(g_porters[slot]);  // its label shows who put it down
    return net::ClaimResult::ok;
}

// SETTLE (spec, host step 6): guest `slot`'s dropped piece came to rest; the host's copy follows if more than 0.3 m off.
net::ClaimResult HostSettle(void* mgr, int slot, const net::FloorClaim& c, const char** why) {
    GuestView& v = g_views[slot];
    const auto it = v.ground.find(c.host_id);
    if (it == v.ground.end() || !it->second.guest_placed)
        return *why = " (not a piece this guest put down)", net::ClaimResult::refused;
    void* b = ById(mgr, c.host_id);
    Rec r;
    if (!b || !ReadRec(b, &r) || !Shareable(mgr, b, r, nullptr))
        return *why = NotLooseWhy(mgr, c.host_id), net::ClaimResult::stale;
    const net::FloorPlace here = PlaceOf(r);
    if (!SettleMoves(here.pos, c.place.pos)) return *why = " (already there)", net::ClaimResult::ok;
    const GuestPose& gp = g_guest_pose[slot];
    if (!DropSpotNear(c.place.pos, gp.pose.pos, gp.have)) return *why = " (too far from the guest)", net::ClaimResult::refused;
    const WorldTransform t = TransformOf(c.place);
    CallSetTransform(b, &t);
    LOG("[floor] settled %llX at guest %d's spot: moved %.2f m", static_cast<unsigned long long>(c.host_id), slot,
        Dist(here.pos, c.place.pos));
    for (int i = 0; i < 3; ++i) it->second.place.pos[i] = c.place.pos[i];
    return net::ClaimResult::ok;
}

// WEAR (protocol 15): a lying piece's case or contents changed in guest `slot`'s game (its shot, fall or repair spray
// on its copy of the piece). The values are absolute, so a claim handled twice, or a hit that also landed here (the
// guest's bullets are fired from its copy here too), ends the same. Only for a loose piece within 200 m of the guest.
net::ClaimResult HostWear(void* mgr, int slot, const net::FloorClaim& c, const char** why) {
    if (HolderOf(c.host_id)) return *why = " (held by a guest)", net::ClaimResult::stale;
    void* b = ById(mgr, c.host_id);
    Rec r;
    if (!b || !ReadRec(b, &r) || !Shareable(mgr, b, r, nullptr))
        return *why = NotLooseWhy(mgr, c.host_id), net::ClaimResult::stale;
    const GuestPose& gp = g_guest_pose[slot];
    const net::FloorPlace here = PlaceOf(r);
    if (gp.have && Dist(here.pos, gp.pose.pos) > 200.0) return *why = " (too far from the guest)", net::ClaimResult::refused;
    char* rec = static_cast<char*>(b);
    if (c.place.case_life >= 0) std::memcpy(rec + kCase, &c.place.case_life, 4);
    if (c.place.contents_life >= 0) std::memcpy(rec + kContents, &c.place.contents_life, 4);
    LOG("[floor] wear from guest %d on %llX: case %.1f -> %.1f, contents %.1f -> %.1f", slot,
        static_cast<unsigned long long>(c.host_id), here.case_life, c.place.case_life, here.contents_life,
        c.place.contents_life);
    return net::ClaimResult::ok;
}

// GONE (spec; issue #3): a piece guest `slot` held was delivered, consumed or lost in its world. The host's record
// leaves the held list, so it is not put back on the floor when the guest leaves. A mission record stays hidden where
// it lies, out of every snapshot (g_used_up: the order can still find its id); any other is deleted after the unlock.
net::ClaimResult HostGone(void* mgr, int slot, const net::FloorClaim& c, const char** why) {
    const int holder = HolderOf(c.host_id);
    if (!holder) return *why = " (not held by a guest)", net::ClaimResult::stale;
    if (!HolderOnly(holder, slot)) return *why = HeldByText(holder), net::ClaimResult::refused;
    const auto it = g_held.find(c.host_id);
    if (it->second.name != c.name) return *why = " (different item)", net::ClaimResult::refused;
    const bool bound = it->second.b != nullptr;
    const bool mission = it->second.mission;
    void* const on_slot = it->second.on_slot;
    const ViewEntry recovery{c.host_id, RestoreSpot(it->second), false, it->second.link};
    const Held gone = it->second;
    g_held.erase(it);
    g_owner.erase(c.host_id);
    void* b = bound ? ById(mgr, c.host_id) : nullptr;
    if (PutAwayOnReturn(gone, b) && !(mission && c.terminal)) g_left[c.host_id] = gone;  // a hand-in finds it by itself
    const bool on_body = b && on_slot && Rd<void*>(b, kSlot) == on_slot;
    if (on_body && !(mission && c.terminal)) {  // off the body first, then as below (a hand-in takes it from the body)
        g_off_body.push_back({c.host_id, PieceMove::away, false, {}, !mission, "the guest used it up", on_slot, recovery});
        if (mission) g_used_up[c.host_id] = gone;
    } else if (mission) {
        g_used_up[c.host_id] = gone;
    } else if (b && !Rd<void*>(b, kSlot)) {
        g_host_deletes.push_back(c.host_id);
    }
    // Delivering together (2026-12-13 18:33: the guest handed in the host's two pieces and its order finished; the
    // host's did not, and the pieces' marker stayed on the guest): a mission piece the guest handed in at a terminal
    // is handed in here too, from the guest's body, at the same terminal.
    if (mission && c.terminal && g_host_handins.size() < 64)
        g_host_handins.push_back({slot, c.host_id, c.terminal, 0, nullptr, on_body ? on_slot : nullptr, recovery});
    PublishSaveView();
    LOG("[floor] guest %d used up %llX (delivered, consumed or lost): %s", slot,
        static_cast<unsigned long long>(c.host_id),
        !mission ? "deleted from your world"
        : c.terminal ? "handed in at a terminal: yours is handed in there too, from their body"
                     : "a mission piece, kept hidden (off your floor)");
    return net::ClaimResult::ok;
}

// Your truck or bike that this order piece of yours lies on, null if it lies on none or a guest has it.
const vehicleprobe::Bed* OrderBed(std::uint64_t id) {
    void* b = g_held.count(id) || g_used_up.count(id) ? nullptr : ById(g_mgr, id);
    void* const slot = b && Rd<std::uint64_t>(b, kMission) ? Rd<void*>(b, kSlot) : nullptr;
    const vehicleprobe::Bed* bed = OnBed(slot) ? BedOf(Rd<void*>(slot, 8)) : nullptr;
    return bed && !bed->copy ? bed : nullptr;
}

// DELIVER (protocol 40; the owner, 2026-12-23: "mule box lost cargo is only deliverable by host, same for the quest"):
// guest `slot` opened a terminal while it holds your order pieces, which its own game does not offer there.
net::ClaimResult HostDeliver(int slot, const net::FloorClaim& c, const char** why) {
    const auto it = g_held.find(c.host_id);
    bool on_bed = false;
    if constexpr (kDevTools) on_bed = it == g_held.end() && OrderBed(c.host_id) != nullptr;
    if (!on_bed && (it == g_held.end() || it->second.owner != slot || !it->second.link))
        return *why = " (not an order piece this guest holds)", net::ClaimResult::stale;
    if (!c.terminal) return *why = " (no terminal)", net::ClaimResult::refused;
    for (HostAsk& a : g_host_asks)
        if (a.slot == slot && a.terminal == c.terminal) {
            if (on_bed && !a.on_bed) a.on_bed = c.host_id;
            return net::ClaimResult::ok;
        }
    if (g_host_asks.size() < 16) g_host_asks.push_back({slot, c.terminal, GetTickCount64(), on_bed ? c.host_id : 0});
    return net::ClaimResult::ok;
}

// Your order pieces in the guests' bodies' slots now. A hand-in from the bodies may take any of them: the game lists
// what every body near the terminal carries, and an order's pieces may be split between two guests.
std::vector<std::uint64_t> PiecesOnBodies(int* of_slot = nullptr, int slot = 0) {
    std::vector<std::uint64_t> out;
    for (const auto& [id, h] : g_held) {
        void* b = h.on_slot && h.link && !h.stored ? ById(g_mgr, id) : nullptr;
        if (!b || Rd<void*>(b, kSlot) != h.on_slot) continue;
        out.push_back(id);
        if (of_slot && h.owner == slot) ++*of_slot;
    }
    return out;
}

// The hand-in from the bodies, with the guest whose lost cargo each piece is (`slot`: for a piece not in g_held): its likes
// are that guest's (score.hpp).
handinprobe::HandIn HandInForGuests(std::uint32_t terminal, const std::vector<std::uint64_t>& ids, int slot, std::string* why,
                                    std::vector<std::uint64_t>* handed, void* vehicle = nullptr) {
    std::vector<std::uint64_t> orders;
    for (std::uint64_t id : ids) {
        const auto it = g_held.find(id);
        orders.push_back(Rd<std::uint64_t>(ById(g_mgr, id), kMission) & kLinkMask);
        score::Carried(orders.back(), it == g_held.end() ? slot : it->second.owner);
    }
    const handinprobe::HandIn r = handinprobe::HandInFromBodies(terminal, ids, why, handed, vehicle);
    if (r != handinprobe::HandIn::done)
        for (std::uint64_t o : orders) score::Carried(o, 0);
    return r;
}

// Your game handed these in from the guests' bodies: no longer held; each guest is told, and its copy goes.
// `off_bed`: those that lay on your truck, which nobody held; guest `slot` opened the terminal.
void HostDelivered(const std::vector<std::uint64_t>& handed, const std::vector<std::uint64_t>& off_bed = {}, int slot = 0) {
    int count[4] = {};
    for (std::uint64_t id : handed) {
        const auto it = g_held.find(id);
        if (it == g_held.end() && std::find(off_bed.begin(), off_bed.end(), id) != off_bed.end()) {
            for (int s = 1; s <= 3; ++s)
                if (g_views[s].served) g_views[s].ledger.Tell(id), g_views[s].ground.erase(id);  // each has a copy on its truck
            g_host_receipts.Forget(id);
            g_owner.erase(id);
            ++count[slot];
        }
        if (it == g_held.end()) continue;
        const int owner = it->second.owner;
        LOG("[floor] your piece %llX was handed in from guest %d's body: told to that guest",
            static_cast<unsigned long long>(id), owner);
        g_views[owner].ledger.Tell(id);
        g_host_receipts.Forget(id);
        g_owner.erase(id);
        g_held.erase(it);
        ++count[owner];
    }
    PublishSaveView();
    for (int s = 1; s <= 3; ++s)
        if (count[s]) feed::Post("%s delivered your cargo (%d)", session::DisplayName(s).c_str(), count[s]);
}

// The guests' asks, one at a time: the hand-in from the bodies at the terminal the guest opened. A terminal that is not
// the pieces' destination lists none of them: nothing is handed in and the guest keeps them. Busy: next frame, up to
// 60 s (the guest asks again when it opens the terminal again). Game thread, without the manager lock.
void HostAsks(ULONGLONG now) {
    if (g_host_asks.empty()) return;
    HostAsk& a = g_host_asks.front();
    auto finish = [&](const char* how) {
        LOG("[floor] guest %d at terminal %u with your order cargo: %s", a.slot, a.terminal, how);
        g_host_asks.erase(g_host_asks.begin());
    };
    int theirs = 0;
    std::vector<std::uint64_t> ids = PiecesOnBodies(&theirs, a.slot), off_bed;
    void* vehicle = nullptr;
    if (const auto* bed = a.on_bed ? OrderBed(a.on_bed) : nullptr) {
        vehicle = bed->node;
        for (const std::uint64_t id : g_bed_ids)
            if (const auto* on = OrderBed(id); on && on->node == vehicle) off_bed.push_back(id);
        ids.insert(ids.end(), off_bed.begin(), off_bed.end());
        theirs += static_cast<int>(off_bed.size());
    }
    const char* wait = !theirs ? "none of them is on its body or on your truck" : handinprobe::HandInBusyWhy();
    if (wait) {
        if (now - a.since > (theirs ? 60000u : 5000u)) return finish((std::string("given up: ") + wait).c_str());
        if (a.waiting != wait) LOG("[floor] guest %d at terminal %u: your game waits (%s)", a.slot, a.terminal, wait);
        a.waiting = wait;
        return;
    }
    std::string why;
    std::vector<std::uint64_t> handed;
    const handinprobe::HandIn r = HandInForGuests(a.terminal, ids, a.slot, &why, &handed, vehicle);
    if (r == handinprobe::HandIn::busy) return;
    if (r == handinprobe::HandIn::refused && vehicle && ids.size() > off_bed.size()) {  // then what is on the bodies, without the truck's
        LOG("[floor] guest %d at terminal %u: not with the truck's cargo (%s): what the bodies carry alone", a.slot, a.terminal, why.c_str());
        return void(a.on_bed = 0);
    }
    if (r == handinprobe::HandIn::done) {
        int gone = 0, still = 0;
        for (const std::uint64_t id : handed)
            if (std::find(off_bed.begin(), off_bed.end(), id) != off_bed.end()) ++(OrderBed(id) ? still : gone);
        if (gone + still)
            selfcheck::Auto("truck-deliver", !still, "guest %d at terminal %u: your game handed in %d piece(s) from your truck, %d of them still on it", a.slot,
                            a.terminal, gone + still, still);
        HostDelivered(handed, off_bed, a.slot);
    }
    finish(why.c_str());
}

// The host's pieces a guest handed in (HostGone): onto that guest's body, then the hand-in from the bodies at the
// same terminal (handinprobe::HandInFromBodies), one terminal at a time. Busy (a menu, a cutscene, loading): next
// frame, up to 60 s. Game thread, without the manager lock (MovePiece takes it).
void HostHandIns(ULONGLONG now) {
    if (g_host_handins.empty()) return;
    HostHandIn& first = g_host_handins.front();
    if (!first.since) first.since = now;
    std::vector<HostHandIn> batch;
    for (const HostHandIn& h : g_host_handins)
        if (h.slot == first.slot && h.terminal == first.terminal) batch.push_back(h);
    auto finish = [&](const char* how) {
        LOG("[floor] guest %d's hand-in at terminal %u, %zu piece(s) of yours: %s", first.slot, first.terminal,
            batch.size(), how);
        const int slot = first.slot;
        const std::uint32_t term = first.terminal;
        std::erase_if(g_host_handins, [&](const HostHandIn& h) { return h.slot == slot && h.terminal == term; });
    };
    // Waits as long as it takes (test 18:44: given up after 60 s "busy" while the host's window was in the background,
    // so the pieces stayed hidden where the guest stood); the reason is logged when it changes.
    if (now - first.since > 30 * 60000) return finish("still waiting after 30 minutes: given up (your pieces stay hidden)");
    const char* wait = handinprobe::HandInBusyWhy();
    void* body = game::BodyInSlot(first.slot);
    void* node = body ? Rd<void*>(Rd<const char*>(body, 0x56D8), 0x50) : nullptr;
    if (!wait && !node) wait = "no body for that guest now";
    if (wait) {
        if (first.waiting != wait)
            LOG("[floor] guest %d's hand-in at terminal %u: your game waits (%s)", first.slot, first.terminal, wait);
        first.waiting = wait;
        return;
    }
    std::vector<std::uint64_t> ids;
    std::vector<void*> moved;
    for (const HostHandIn& h : batch) {
        void* b = ById(g_mgr, h.id);
        std::string what;
        // Handed in from the truck: off yours, then onto their body as any other.
        if (void* on = b ? Rd<void*>(b, kSlot) : nullptr; on && on == h.on_slot && OnBed(on)) MovePiece(b, PieceMove::away, nullptr, nullptr, &what);
        if (b && Rd<void*>(b, kSlot)) {
            // Already on their body (real cargo on the body): only from the very slot it was in on that body; any
            // other slot (yours, a shelf, the stash) is not this hand-in's piece.
            if (h.on_slot && Rd<void*>(b, kSlot) == h.on_slot) {
                ids.push_back(h.id);
                continue;
            }
            LOG("[floor] your piece %llX for guest %d's hand-in is in another slot (%p, not their body's %p): not "
                "handed in", static_cast<unsigned long long>(h.id), first.slot, Rd<void*>(b, kSlot), h.on_slot);
            break;
        }
        if (!b || !MovePiece(b, PieceMove::onto, nullptr, node, &what)) {
            LOG("[floor] your piece %llX for guest %d's hand-in: %s", static_cast<unsigned long long>(h.id), first.slot,
                b ? what.c_str() : "no longer in your world");
            break;
        }
        ids.push_back(h.id), moved.push_back(b);
    }
    // All or nothing: the guest handed in every piece of this batch, so your game hands in all of them or none (a
    // part would leave the two games disagreeing about the delivery).
    // Not handed in: every piece of the batch off the body, hidden (a used-up piece left in a body slot would stay
    // there for good).
    auto put_away = [&] {
        for (const HostHandIn& h : batch) {
            void* b = ById(g_mgr, h.id);
            std::string what;
            if (b && Rd<void*>(b, kSlot) && (Rd<void*>(b, kSlot) == h.on_slot || std::count(moved.begin(), moved.end(), b)))
                MovePiece(b, PieceMove::away, nullptr, nullptr, &what);
        }
    };
    if (ids.size() != batch.size()) {
        put_away();
        return finish("not every piece could go: nothing handed in, your pieces stay hidden");
    }
    std::string why;
    // Other order pieces on the bodies there go along (a second guest beside it with a lost parcel made the game's list
    // hold a piece that was not this batch's, and the whole hand-in was refused).
    std::vector<std::uint64_t> allowed = PiecesOnBodies(), handed;
    allowed.insert(allowed.end(), ids.begin(), ids.end());
    const handinprobe::HandIn r = HandInForGuests(first.terminal, allowed, first.slot, &why, &handed);
    if (r == handinprobe::HandIn::done) {
        HostDelivered(handed);
        const bool ours = std::any_of(ids.begin(), ids.end(), [&](std::uint64_t id) { return std::count(handed.begin(), handed.end(), id); });
        if (!ours) {
            put_away();
            return finish(("only other pieces, yours stay hidden: " + why).c_str());
        }
        for (std::uint64_t id : ids) g_used_up.erase(id);
        return finish(why.c_str());
    }
    put_away();  // not handed in: hidden again where the body is
    if (r == handinprobe::HandIn::refused) finish(("refused, your pieces stay hidden: " + why).c_str());
}

// Real cargo on the body (stage 1; the owner chose it 2026-12-13, shared-orders-design.md): a host piece a guest
// holds goes into that guest's body's slot (the slot type the guest carries it in, from its cargo message; else the
// backpack), shown, so it moves with the body, its tags and scans find it there and the body shows no copy of it.
// Taken off the body when the guest puts it down, uses it up or leaves (g_off_body). Game thread, without the
// manager lock (MovePiece: the mission code the slot moves reach takes it itself).
void ShowOnBody(void* b) {
    if (void* e = EntityOf(b)) {
        game::SetEntityHidden(e, false);
        HideTree(e, false, 0);
    }
}
void DrainOffBody() {
    if (!g_mgr) return;
    for (auto it = g_off_body.begin(); it != g_off_body.end();) {
        void* b = ById(g_mgr, it->id);
        if (b && !CanFinishDetach(it->expected_slot, Rd<void*>(b, kSlot))) {
            LOG("[floor] pending detach %llX cancelled: another carrier has it", static_cast<unsigned long long>(it->id));
            it = g_off_body.erase(it);
            continue;
        }
        std::string what = "no longer in your world";
        const bool moved = b && MovePiece(b, it->how, it->have_t ? &it->t : nullptr, nullptr, &what);
        if (b && !moved && what.rfind("the manager lock is busy", 0) == 0) {  // detached already: shown next frame
            ++it;
            continue;
        }
        if (moved && it->then_delete) g_host_deletes.push_back(it->id);
        LOG("[floor] your piece %llX off the guest's body (%s): %s%s", static_cast<unsigned long long>(it->id), it->why,
            what.c_str(), moved && it->then_delete ? "; deleted next" : "");
        it = g_off_body.erase(it);
    }
}

// The cargo of a guest who left, out of harm's way: PlaceForLeft. After DrainOffBody, without the manager lock (MovePiece).
void StoreLeft() {
    if (!kDevTools || g_left_pieces.empty() || !g_off_body.empty() || !g_mgr) return;
    constexpr double kLockerM = 50, kTruckM = 30;
    constexpr std::uint8_t kPublicLocker = 0x1C;
    int in[3] = {}, wrong = 0;
    const int owner = g_left_pieces.front().owner;
    for (const LeftPiece& p : g_left_pieces) {
        void* const b = ById(g_mgr, p.id);
        if (!b || Rd<void*>(b, kSlot)) continue;  // gone, or somebody has it
        void* const node = stationprobe::CargoNodeNear(p.at, kLockerM);
        void* const locker = node ? CallSlotByType(node, kPublicLocker) : nullptr;
        const vehicleprobe::Bed* truck = nullptr;
        double truck_m = kTruckM;
        for (const auto& bed : g_beds)
            if (const double d = Distance(bed.pos, p.at); d <= truck_m && !bed.bike && !bed.copy) truck = &bed, truck_m = d;
        void* const bed = truck ? CallSlotByType(truck->node, kBedSlotType) : nullptr;
        // Taking a piece with both flags out of a slot would use it up.
        const LeftAt to = PlaceForLeft((Rd<std::uint32_t>(b, kFlags) & kConsumedOnDetach) != kConsumedOnDetach, CallFits(locker, b), CallFits(bed, b));
        std::string what = "stays on the ground";
        const bool ok = to == LeftAt::ground || MovePiece(b, PieceMove::onto, nullptr, to == LeftAt::locker ? node : truck->node, &what,
                                                          to == LeftAt::locker ? kPublicLocker : kBedSlotType);
        ++in[ok ? static_cast<int>(to) : static_cast<int>(LeftAt::ground)], wrong += !ok;
        LOG("[floor] guest %d left: %llX %s (locker nearby %s, truck nearby %s): %s", p.owner, static_cast<unsigned long long>(p.id),
            to == LeftAt::locker ? "into the locker" : to == LeftAt::truck ? "onto the truck" : "on the ground", locker ? "yes" : "no", truck ? "yes" : "no", what.c_str());
    }
    g_left_pieces.clear();
    if (!(in[0] + in[1] + in[2])) return;
    std::string where;
    const char* const names[] = {"in the shared locker", "on the truck", "on the ground"};
    for (int i = 0; i < 3; ++i)
        if (in[i]) where += (where.empty() ? "" : ", ") + std::to_string(in[i]) + " " + names[i];
    feed::Post("Player %d left. Their cargo: %s", owner + 1, where.c_str());
    selfcheck::Auto("left-cargo", !wrong, "guest %d left, cargo: %s; %d piece(s) could not be moved", owner, where.c_str(), wrong);
    if (in[0] + in[1]) selfcheck::Ask("left-cargo", "Player %d left. Is their cargo %s?", owner + 1, where.c_str());
}

// Between your trucks and the guests: what a guest took off a truck leaves its slot, what one loaded goes onto it. Without the manager
// lock, as every move in or out of a slot (MovePiece).
void HostBeds() {
    for (auto it = g_held.begin(); it != g_held.end();) {
        const std::uint64_t id = it->first;
        Held& h = it->second;
        void* b = h.b && (h.off_bed || h.to_bed) ? ById(g_mgr, id) : nullptr;
        ++it;
        if (!b) continue;
        std::string what;
        if (h.off_bed) {
            if (Rd<void*>(b, kSlot) == h.on_slot) MovePiece(b, PieceMove::away, nullptr, nullptr, &what);
            if (Rd<void*>(b, kSlot) == h.on_slot) continue;  // next frame
            h.on_slot = nullptr, h.off_bed = false;
            PublishSaveView();
            LOG("[floor] %llX off your truck, guest %d has it: %s", static_cast<unsigned long long>(id), h.owner, what.c_str());
        }
        if (!h.to_bed) continue;
        if (h.on_slot) {
            if (Rd<void*>(b, kSlot) == h.on_slot) MovePiece(b, PieceMove::away, nullptr, nullptr, &what);
            if (Rd<void*>(b, kSlot) == h.on_slot) continue;
            h.on_slot = nullptr;
        }
        h.to_bed = false;
        const vehicleprobe::Bed* bed = BedNear(h.bed_at, false, h.bed_bike);
        const bool ok = bed && !Rd<void*>(b, kSlot) && OntoBed(b, *bed, &what);
        LOG("[floor] %llX, which guest %d loaded, onto your truck %08X: %s%s", static_cast<unsigned long long>(id), h.owner,
            bed ? BedId(bed->node) : 0u, bed ? what.c_str() : "it is not there any more", ok ? "" : "; it stays with the guest");
        if (!ok) continue;
        ShowOnBody(b);
        Rec r;
        GuestView& v = g_views[h.owner];
        HostPiece& p = v.ground[id];  // in its next list at once, as a drop
        p = HostPiece{};
        p.b = b, p.name = h.name, p.mission = h.mission, p.link = h.link, p.bed = true, p.bike = bed->bike;
        if (ReadRec(b, &r)) p.place = PlaceOf(r);
        std::memcpy(p.place.pos, bed->pos, sizeof(p.place.pos));
        p.dist = Dist(p.place.pos, v.center);
        p.presence.present = true, p.here = true;
        g_bed_ids_ms = 0;
        g_owner.erase(id);
        g_host_receipts.Forget(id);
        g_held.erase(id);  // `it` is past it
        PublishSaveView();
    }
}

void HostBodies(ULONGLONG now) {
    DrainOffBody();
    if (game::ReadGameState().loading) return;
    StoreLeft();
    HostBeds();
    for (auto& [id, h] : g_held) {
        if (!h.b || h.off_bed || h.to_bed) continue;
        if (h.stored) {
            // Engine detach must run outside the baggage lock. Retry while the same
            // body slot is still occupied, never pull from a different carrier.
            if (h.on_slot && now - h.body_try_ms >= 250) {
                h.body_try_ms = now;
                void* b = ById(g_mgr, id);
                std::string reason;
                if (b && Rd<void*>(b, kSlot) == h.on_slot &&
                    MovePiece(b, PieceMove::away, nullptr, nullptr, &reason)) {
                    h.on_slot = nullptr;
                    PublishSaveView();
                    LOG("[floor] stored %llX detached from guest %d", static_cast<unsigned long long>(id), h.owner);
                }
            }
            continue;
        }
        if (h.on_slot) {
            // The room clothes carry nothing: the pieces (and their outline) stayed on the copy's back there.
            // Checked again while there: a piece moved to another slot, or whose entity is new, came back into view
            // (2026-12-20: a lost cargo case on the guest sitting in the room).
            // In a hand: the hand slots take no real piece, so it stays on the back, unseen, and the body has a copy in its hand.
            std::uint8_t carried = 0;
            const bool in_hand = puppet::HostPieceSlotType(h.owner, static_cast<std::uint32_t>(id), &carried) && net::HandSlot(carried);
            if (const bool room = in_hand || puppet::InRoom(h.owner); room || h.room_hidden) {
                const bool change = room != h.room_hidden;
                h.room_hidden = room;
                void* b = ById(g_mgr, id);
                if (void* e = b && Rd<void*>(b, kSlot) == h.on_slot ? EntityOf(b) : nullptr;
                    e && (change || !game::EntityHiddenOverride(e))) {
                    game::SetEntityHidden(e, room);
                    HideTree(e, room, 0);
                }
            }
            // Put on while the guest still held it in a hand, it went to the backpack and stayed there: moved to where
            // the guest has it since (the hand slots take no real piece).
            std::uint8_t want = 0;
            if (now - h.body_try_ms >= 1000 && puppet::HostPieceSlotType(h.owner, static_cast<std::uint32_t>(id), &want) &&
                !net::HandSlot(want) && want != h.slot_tried && want != Rd<std::uint8_t>(h.on_slot, 0)) {
                h.body_try_ms = now, h.slot_tried = want;
                void* b = ById(g_mgr, id);
                std::string what;
                if (b && Rd<void*>(b, kSlot) == h.on_slot &&
                    (Rd<std::uint32_t>(b, kFlags) & kConsumedOnDetach) != kConsumedOnDetach &&
                    MovePiece(b, PieceMove::away, nullptr, nullptr, &what)) {
                    LOG("[floor] held %llX moves on guest %d's body: slot type %u -> %u (%s)",
                        static_cast<unsigned long long>(id), h.owner, Rd<std::uint8_t>(h.on_slot, 0), want, what.c_str());
                    h.on_slot = nullptr, h.body_tries = 0, h.body_try_ms = 0;
                }
            }
        }
        if (h.on_slot || h.body_tries >= 3) continue;
        if (!h.since) h.since = now;
        if (now - h.body_try_ms < 1000) continue;
        void* body = game::BodyInSlot(h.owner);
        void* node = body ? Rd<void*>(Rd<const char*>(body, 0x56D8), 0x50) : nullptr;
        void* b = ById(g_mgr, id);
        if (!node || !b || Rd<void*>(b, kSlot)) continue;
        if ((Rd<std::uint32_t>(b, kFlags) & kConsumedOnDetach) == kConsumedOnDetach) {
            h.body_tries = 3;  // keep the hidden fallback: the game would consume it on detach
            LOG("[floor] held %llX left off the body: detach would consume it", static_cast<unsigned long long>(id));
            continue;
        }
        std::uint8_t type = kBodyHandSlot;
        const bool known = puppet::HostPieceSlotType(h.owner, static_cast<std::uint32_t>(id), &type);
        if (!known && now - h.since < 3000) continue;  // the guest's cargo message names its slot soon
        h.body_try_ms = now;
        std::string what;
        bool ok = MovePiece(b, PieceMove::onto, nullptr, node, &what, type);
        if (!ok && type != kBodyHandSlot) {
            what += "; then the backpack: ";
            std::string again;
            ok = MovePiece(b, PieceMove::onto, nullptr, node, &again, kBodyHandSlot);
            what += again;
        }
        if (ok) {
            h.on_slot = Rd<void*>(b, kSlot);
            ShowOnBody(b);
            h.room_hidden = false;
            PublishSaveView();
        } else {
            ++h.body_tries;
        }
        LOG("[floor] held %llX (guest %d) onto the guest's body, slot type %u (%s): %s%s",
            static_cast<unsigned long long>(id), h.owner, type, known ? "as the guest carries it" : "not in its cargo yet",
            what.c_str(), ok ? ", shown there (entity " : h.body_tries >= 3 ? ": given up, it stays hidden and follows the guest" : ": tried again in 1 s");
        if (ok) LOG("[floor]   entity %p, hidden %d", EntityOf(b), EntityOf(b) ? game::EntityHiddenOverride(EntityOf(b)) : -1);
    }
}

void HostDeletes(void* mgr, ULONGLONG) {
    for (std::uint64_t id : g_host_deletes) {
        void* b = ById(mgr, id);
        if (!b || Rd<void*>(b, kSlot) || g_held.count(id)) continue;
        CallDelete(mgr, b);
        LOG("[floor] deleted %llX (B %p): the guest used it up, or left holding it (it is theirs now)",
            static_cast<unsigned long long>(id), b);
    }
    g_host_deletes.clear();
}

// NEW_DROP (2026-12-10): guest `slot` put down a piece of its own: the host makes the same piece where it lies (after
// the unlock: HostCreates). It is then a host floor piece like any other: in every guest's snapshot, and the dropping
// guest adopts its own piece as the mirror (same name, within 5 m). An order piece you have too is not made: each of you
// has their own already (the owner, 2026-12-25 20:25:49: a creature both had, in two copies of one save, was there twice, and
// the made one was saved).
bool HaveOrderPiece(void* mgr, std::uint64_t link, std::uint32_t name) {
    constexpr std::size_t kAllRecords = 0x80;
    const auto n = Rd<std::int32_t>(mgr, kAllRecords);
    void* const* list = Rd<void* const*>(mgr, kAllRecords + 8);
    for (std::int32_t i = 0; list && i < n && i < 0x8000; ++i) {
        void* b = Rd<void*>(list, std::size_t(i) * 8);
        const auto state = Rd<std::uint8_t>(b, kState);
        if (b && state != 0 && state != 3 && !(Rd<std::uint32_t>(b, kFlags) & 0xA) && Rd<std::uint64_t>(b, kMission) == link &&
            Rd<std::uint32_t>(Rd<void*>(b, kItem), kItemName) == name)
            return true;
    }
    return false;
}

net::ClaimResult HostNewDrop(void* mgr, int slot, const net::FloorClaim& c, const char** why) {
    const GuestPose& gp = g_guest_pose[slot];
    if (!DropSpotNear(c.place.pos, gp.pose.pos, gp.have, kNewDropNearM)) return *why = " (too far from the guest)", net::ClaimResult::refused;
    if (c.host_id && HaveOrderPiece(mgr, c.host_id, c.name)) return *why = " (order cargo you have your own of: no second one is made)", net::ClaimResult::refused;
    if (g_host_creates.size() >= 32) return *why = " (too many waiting)", net::ClaimResult::refused;
    g_host_creates.push_back({slot, c, g_porters[slot]});
    return *why = " (made in your world next)", net::ClaimResult::ok;
}

// Context NL: the guests' new drops made in this world (Request takes the manager lock itself), up to 4 a frame; one
// the game refuses (busy, an area load) is asked again next frame, 3 times at most.
// A guest's new drop made here: its saved state goes on once the record can be found (ApplySavedPending).
struct SavedPending {
    std::uint64_t id;
    net::FloorPlace place;
    ULONGLONG until;
};
std::vector<SavedPending> g_saved_pending;

void ApplySavedPending(void* mgr, ULONGLONG now) {
    for (auto it = g_saved_pending.begin(); it != g_saved_pending.end();) {
        void* b = ById(mgr, it->id);
        if (b && (!it->place.has_block || Rd<void*>(b, 0xD0) || now >= it->until)) {
            WriteSaved(b, it->place, "a guest's new drop");
            ProbeSavedFields(b, "a guest's new drop, made here");
            it = g_saved_pending.erase(it);
        } else if (now >= it->until) {
            LOG("[floor] saved state for %llX not written: the record was not found in 5 s",
                static_cast<unsigned long long>(it->id));
            it = g_saved_pending.erase(it);
        } else {
            ++it;
        }
    }
}

void HostCreates(void* mgr, ULONGLONG now) {
    int made = 0;
    for (auto it = g_host_creates.begin(); it != g_host_creates.end() && made < 4;) {
        const net::FloorClaim& c = it->claim;
        if (!CallItemByName(c.name)) {
            LOG("[floor] guest %d's new drop: name %08X is unknown in this game: not made", it->slot, c.name);
            it = g_host_creates.erase(it);
            continue;
        }
        alignas(16) std::uint8_t req[0xF0] = {};
        CallRequestInit(req);
        std::memcpy(req + 0x10, &c.name, 4);
        std::memcpy(req + 0x18, c.place.pos, 24);
        std::memcpy(req + 0x30, c.place.rot, 36);
        const float lives[3] = {c.place.case_life, c.place.contents_life, c.place.amount};
        std::memcpy(req + 0xB4, &lives[0], 4);
        std::memcpy(req + 0xBC, &lives[1], 4);
        std::memcpy(req + 0xC4, &lives[2], 4);
        std::uint64_t out = ~0ull;
        CallRequest(mgr, &out, req);
        ++made;
        if (out == ~0ull && ++it->tries < 3) {
            ++it;
            continue;
        }
        if (out != ~0ull) {
            g_owner[out].Dropped(it->who);
            if (g_saved_pending.size() < 64) g_saved_pending.push_back({out, c.place, now + 5000});
        }
        LOG("[floor] guest %d's new drop (its piece %X): %s %llX, name %08X at %.2f %.2f %.2f", it->slot, c.guest_key,
            out == ~0ull ? "the game refused it 3 times: not made" : "made as", static_cast<unsigned long long>(out),
            c.name, c.place.pos[0], c.place.pos[1], c.place.pos[2]);
        it = g_host_creates.erase(it);
    }
}

// LOAD: guest `slot` put a piece it holds on the truck that stands at the claim's place. Yours is that truck in your world: the piece
// goes onto it (HostBeds) and is nobody's from then on, whoever leaves. No such truck here: it stays the guest's.
net::ClaimResult HostLoad(void* mgr, int slot, const net::FloorClaim& c, const char** why) {
    const auto it = g_held.find(c.host_id);
    if (it == g_held.end() || it->second.owner != slot) return *why = " (not held by this guest)", net::ClaimResult::refused;
    Held& h = it->second;
    void* b = ById(mgr, c.host_id);
    if (!h.b || !b) return *why = " (not in this world now)", net::ClaimResult::stale;
    if (h.name != c.name) return *why = " (different item)", net::ClaimResult::refused;
    if (h.off_bed) return *why = " (still coming off a truck)", net::ClaimResult::stale;
    if ((Rd<std::uint32_t>(b, kFlags) & kConsumedOnDetach) == kConsumedOnDetach) return *why = " (taking it off again would use it up)", net::ClaimResult::refused;
    if (!BedNear(c.place.pos, false, c.terminal == 1)) return *why = " (no truck of yours stands there)", net::ClaimResult::refused;
    h.to_bed = true, h.bed_bike = c.terminal == 1, h.stored = false;
    std::memcpy(h.bed_at, c.place.pos, sizeof(h.bed_at));
    WriteLives(b, c.place);
    return net::ClaimResult::ok;
}

// The pieces your own sticky gun pulls in, until each has landed: then it is yours alone.
std::unordered_map<std::uint64_t, ULONGLONG> g_hooked;  // when it was last seen on its way
void HostHooked(void* mgr, ULONGLONG now) {
    std::erase_if(g_hooked, [&](const auto& piece) {
        const std::uint64_t id = piece.first;
        void* b = ById(mgr, id);
        if (b && !Rd<void*>(b, kSlot) && now - piece.second < kLandMs) return false;
        if (b && Rd<void*>(b, kSlot))
            selfcheck::Auto("hook-one-owner", !g_held.count(id), "your sticky gun brought %llX in, %s", static_cast<unsigned long long>(id),
                            g_held.count(id) ? "and a guest holds it too" : "no guest holds it");
        else LOG("[floor] your sticky gun let %llX go", static_cast<unsigned long long>(id));
        return true;
    });
}

bool OrderBusyNow() {
    const auto state = game::ReadGameState();
    return OrderBusy(state.known, state.loading, state.cutscene, state.lo);
}

void HostClaim(void* mgr, int slot, const net::FloorClaim& c, ULONGLONG now) {
    net::ClaimResult result = net::ClaimResult::refused;
    const char* why = "";
    const bool store = c.op == net::ClaimOp::store;
    if (c.op == net::ClaimOp::take || store) {
        const int holder = HolderOf(c.host_id);
        if (!TakeAllowed(holder, slot)) {
            why = HeldByText(holder);  // two guests reached for the same piece: the first take won
        } else if (holder == slot) {
            auto& h = g_held.at(c.host_id);
            if (h.name != c.name) why = " (different item)", result = net::ClaimResult::stale;
            else {
                h.deferred_drop.reset();  // picked back up before the original streamed in
                h.to_bed = false;         // or off the truck again before it was on yours
                if (h.stored != store) {
                    h.stored = store;
                    h.body_tries = 0;
                    h.since = now;
                }
                result = net::ClaimResult::ok;
                why = store ? " (reserved in MULE storage)" : " (held by this guest)";
            }
        } else if (!Get().entity_set_hidden) {
            why = " (entity_set_hidden not found: a held piece could not be hidden)";
        } else if (!g_save_view) {
            why = " (no save view: a held piece would be lost from your save)";
        } else {
            void* b = ById(mgr, c.host_id);  // a live read, never only the snapshot
            Rec r;
            std::uint32_t name = 0;
            if (g_used_up.contains(c.host_id)) {
                why = " (already consumed or reserved for recovery)", result = net::ClaimResult::stale;
            } else if (!b || !ReadRec(b, &r) || !(Shareable(mgr, b, r, &name) || (!store && ShareableOnBed(mgr, b, r, &name)))) {
                // Refused: somebody carries it, and the guest gives its copy up. Not in this world now: the guest keeps it.
                why = NotLooseWhy(mgr, c.host_id);
                if (!b) result = net::ClaimResult::stale;
                // Its take out of the box is on its way: refused, the guest put away what it had just taken (2026-12-28 22:52:00).
                else if (posts::Takes(slot, c.host_id)) why = " (this guest is taking it out of a post)", result = net::ClaimResult::stale;
            } else if (name != c.name) {
                why = " (different item)", result = net::ClaimResult::stale;
            } else if (Caught(mgr, b) || g_hooked.count(c.host_id)) {
                why = " (your sticky gun has it)";  // hidden now, it would still land on your truck: there twice
            } else if (r.At<std::uint64_t>(kMission) && OrderBusyNow()) {
                // A guest took an order's five pieces while the host's scene showed how to load them: the host's cargo
                // screen opened with nothing to load and never closed (2026-12-19 22:16).
                why = " (order cargo, and the host is in a cutscene, the ring menu or the cargo screen)";
            } else if ((c.terminal & kRestore) &&
                       (c.name != name || !g_host_receipts.Allows(c.host_id, r.At<std::uint64_t>(kMission),
                                                                name, c.guest_key, c.terminal))) {
                why = " (expired or mismatched ownership receipt)";
            } else if (const unsigned labels_before = game::LabelListsHolding(mgr, b); HideRecord(b, true)) {
                const auto link = r.At<std::uint64_t>(kMission);
                if (!(c.terminal & kRestore)) {
                    g_host_receipts.Forget(c.host_id);
                    if (link && c.name == name && c.terminal && g_receipts_enabled)
                        // The wire key can be zero. Mark it as a partial ID.
                        g_host_receipts.Put({c.host_id, {(1ull << 32) | c.guest_key, link, name}, c.terminal});
                } else {
                    LOG("[floor] restored mission %llX to returning guest %d",
                        static_cast<unsigned long long>(c.host_id), slot);
                }
                Held& held = g_held[c.host_id] = {b, name, r.At<std::uint64_t>(kMission) != 0, r.At<std::uint64_t>(kMission), PlaceOf(r), slot, store};
                if (void* const from = r.At<void*>(kSlot)) {  // off your truck: out of its slot after the lock (HostBeds)
                    held.on_slot = from, held.off_bed = true;
                    if (const auto* bed = BedOf(Rd<void*>(from, 8))) std::memcpy(held.taken_at.pos, bed->pos, sizeof(bed->pos));
                    LOG("[floor] guest %d takes %llX off your truck %08X", slot, static_cast<unsigned long long>(c.host_id), BedId(Rd<void*>(from, 8)));
                }
                PublishSaveView();  // at once: a save may start before the end of this frame
                // Off every guest's floor at once: the others put their mirror away and see it on this guest's body.
                for (GuestView& v : g_views) v.ground.erase(c.host_id);
                result = net::ClaimResult::ok;
                if (store) LOG("[floor] guest %d stored %llX in a MULE post", slot, static_cast<unsigned long long>(c.host_id));
                else LOG("[floor] grant take req %u for %llX to guest %d: hidden where it lies (B %p, entity %p, %s the "
                    "world index) until it goes onto its body; label lists before %X, after %X", c.req,
                    static_cast<unsigned long long>(c.host_id), slot, b, EntityOf(b),
                    Rd<std::uint64_t>(b, kIndexHandle) ? "still in" : "out of", labels_before,
                    game::LabelListsHolding(mgr, b));
                ProbeSavedFields(b, "the host's piece a guest took");
                if (!store) feed::Debug("%s picked up cargo from your floor", session::DisplayName(slot).c_str());
            } else {
                why = " (its entity could not be hidden)";
            }
        }
    } else if (c.op == net::ClaimOp::drop) {
        result = HostDrop(mgr, slot, c, &why);
        if (result == net::ClaimResult::ok && !g_held.count(c.host_id))
            LOG("[floor] grant drop req %u for %llX: back on your floor where guest %d put it", c.req,
                static_cast<unsigned long long>(c.host_id), slot);
    } else if (c.op == net::ClaimOp::settle) {
        // Answered too (the spec lets it go unanswered): an unanswered claim stays open on the guest for 10 s, taking
        // one of its 11 places, and would be handled again at every repeat.
        result = HostSettle(mgr, slot, c, &why);
    } else if (c.op == net::ClaimOp::gone) {
        result = HostGone(mgr, slot, c, &why);
    } else if (c.op == net::ClaimOp::wear) {
        result = HostWear(mgr, slot, c, &why);
    } else if (c.op == net::ClaimOp::deliver) {
        result = HostDeliver(slot, c, &why);
    } else if (c.op == net::ClaimOp::load) {
        result = HostLoad(mgr, slot, c, &why);
    } else {  // new_drop
        result = HostNewDrop(mgr, slot, c, &why);
    }
    if (result == net::ClaimResult::ok && (c.op == net::ClaimOp::drop || c.op == net::ClaimOp::gone))
        g_host_receipts.Forget(c.host_id);
    g_views[slot].ledger.Answer(c.req, result, c.host_id, now);
    LOG("[floor] guest %d claim %s req %u host %llX: %s%s", slot, OpName(c.op), c.req,
        static_cast<unsigned long long>(c.host_id), ResultName(result), why);
}

struct Loose {
    std::uint64_t id;
    void* b;
    std::uint32_t name;
    bool mission;
    std::uint64_t link;
    net::FloorPlace place;
    bool bed = false, bike = false;
};

// One served guest's view against this poll's loose pieces: the 150 m (guest) / 60 m (host) test and the 2-poll
// presence, around that guest.
void PollView(void* mgr, int slot, GuestView& v, const std::vector<Loose>& loose) {
    const GuestPose& gp = g_guest_pose[slot];
    for (int i = 0; i < 3; ++i) v.center[i] = gp.have ? gp.pose.pos[i] : g_me[i];
    for (auto& [id, p] : v.ground) p.here = false;
    for (const Loose& l : loose) {
        const double d = Dist(l.place.pos, v.center);
        if (d > kGuestRadius && Dist(l.place.pos, g_me) > kHostRadius) continue;
        HostPiece& p = v.ground[l.id];
        p.b = l.b, p.name = l.name, p.mission = l.mission, p.link = l.link, p.place = l.place, p.dist = d, p.bed = l.bed, p.bike = l.bike;
        if (l.bed) p.guest_placed = false;
        p.here = true;
    }
    std::string added, removed;
    int n_added = 0, n_removed = 0;
    for (auto it = v.ground.begin(); it != v.ground.end();) {
        HostPiece& p = it->second;
        const int change = p.presence.Update(p.here);
        char one[64];
        if (change > 0 && ++n_added <= 8) {
            std::snprintf(one, sizeof(one), " %llX", static_cast<unsigned long long>(it->first));
            added += one;
        }
        if (change < 0) {
            // Taken: the record is still this piece, now in a slot (the host or a guest picked it up). Out of range:
            // still a loose piece, beyond the radius. Otherwise gone (delivered, consumed, deleted, unloaded).
            const char* reason = "gone";
            Rec r;
            if (ById(mgr, it->first) == p.b && ReadRec(p.b, &r)) {
                if (r.At<void*>(kSlot)) reason = "taken";
                else if (Shareable(mgr, p.b, r, nullptr)) reason = "out of range";
            }
            if (++n_removed <= 8) {
                std::snprintf(one, sizeof(one), " %llX (%s)", static_cast<unsigned long long>(it->first), reason);
                removed += one;
            }
        }
        if (!p.presence.present && !p.here) it = v.ground.erase(it);
        else ++it;
    }
    if (n_added || n_removed) {
        std::size_t present = 0, held = 0;
        for (const auto& [id, p] : v.ground) present += p.presence.present;
        for (const auto& [id, h] : g_held) held += h.owner == slot;
        LOG("[floor] guest %d's snapshot: %zu piece(s) on the floor, %zu held by it;%s%s%s%s%s", slot, present, held,
            n_added ? " added" : "", added.c_str(), n_added > 8 ? " ..." : "", n_removed ? "; removed" : "",
            removed.c_str());
    }
}

// g_left: the records that are back in this world, put away as in HostRestore. Another piece or carrier is left alone.
void PutAwayLeft(void* mgr, ULONGLONG) {
    for (auto it = g_left.begin(); it != g_left.end();) {
        void* b = ById(mgr, it->first);
        const Held& h = it->second;
        const auto action = ResolveHeld({it->first, h.name, h.link}, IdentityOf(b), Rd<void*>(b, kSlot) != nullptr, false);
        if (action == HeldAction::wait) {
            ++it;
            continue;
        }
        if (action == HeldAction::bind) {
            if (h.mission) g_used_up[it->first] = h, HideRecord(b, true);
            else g_host_deletes.push_back(it->first);
        }
        LOG("[floor] %llX is back in your world after guest %d used it up: %s",
            static_cast<unsigned long long>(it->first), h.owner,
            action != HeldAction::bind ? "another piece or carrier, left alone"
            : h.mission                ? "a mission piece, kept hidden"
                                       : "deleted next");
        it = g_left.erase(it);
    }
}

// Finds that parcel, and looks once whether its gear is here to be taken. Context L.
void WatchFirstCargo(void* mgr, ULONGLONG now) {
    static ULONGLONG s_next = 0, s_since = 0;
    if (now < s_next) return;
    s_next = now + 100;
    if (!orders::IsShared(orderlog::kSecondOrder)) return void(g_first_parcel = 0);
    std::uint64_t parcel = 0;
    int gear = 0;
    const auto n = Rd<std::int32_t>(mgr, 0x80);  // every record
    void* const* list = Rd<void* const*>(mgr, 0x88);
    for (std::int32_t i = 0; list && i < n && i < 0x8000; ++i) {
        const void* b = Rd<void*>(list, std::size_t(i) * 8);
        const auto state = Rd<std::uint8_t>(b, kState);
        if (!b || state == 0 || state == 3) continue;
        const auto id = Rd<std::uint64_t>(b, kId);
        if ((Rd<std::uint64_t>(b, kMission) & kLinkMask) == orderlog::kSecondOrder) parcel = id;
        else gear += IsFirstGear(Rd<std::uint32_t>(Rd<void*>(b, kItem), kItemName), id, g_first_parcel) && !RecordHidden(b);
    }
    if (parcel && parcel != g_first_parcel) g_first_parcel = parcel, s_since = now;
    if (!s_since || now - s_since < 8000 || game::ReadGameState().cutscene) return;  // a scene hides all cargo
    s_since = 0;
    selfcheck::Auto("first-gear", gear == 4, "%d of the 4 pieces of extra gear made with the first delivery are here to take", gear);
}

void HostLocked(void* mgr, ULONGLONG now) {
    CacheStash(mgr);
    WatchFirstCargo(mgr, now);
    RunFollowups(mgr, now);
    PutAwayLeft(mgr, now);
    // 3. Held records: still there, still loose, still hidden (a new entity is hidden again).
    for (auto it = g_held.begin(); it != g_held.end();) {
        void* b = ById(mgr, it->first);
        Held& h = it->second;
        void* slot = b ? Rd<void*>(b, kSlot) : nullptr;
        if (slot && slot != h.on_slot) {
            // A scene can keep the body alive. Verify its current carrier
            // from scratch, never trust the previous world's slot address.
            void* body = game::BodyInSlot(h.owner);
            void* node = body ? Rd<void*>(Rd<void*>(body, 0x56D8), 0x50) : nullptr;
            // The backpack is a node of its own: its slot is found through the body's.
            if (node && (node == Rd<void*>(slot, 8) || CallSlotByType(node, Rd<std::uint8_t>(slot, 0)) == slot)) h.on_slot = slot;
        }
        const HeldIdentity live = IdentityOf(b);
        const auto action = ResolveHeld({it->first, h.name, ExpectedLink(h, b, live.link)}, live,
                                        slot && slot != h.on_slot, h.deferred_drop.has_value());
        if (action == HeldAction::wait) {
            if (h.b || h.on_slot) {
                LOG("[floor] held %llX guest %d: absent, ownership reserved", static_cast<unsigned long long>(it->first), h.owner);
                SuspendHeld(h);
                PublishSaveView();
            }
            ++it;
            continue;
        }
        if (action == HeldAction::release) {
            LOG("[floor] held %llX guest %d: different identity or carrier, left alone",
                static_cast<unsigned long long>(it->first), h.owner);
            if (b && RecordHidden(b)) HideRecord(b, false);  // no longer the guest's: seen again where it is now
            it = g_held.erase(it);
            PublishSaveView();
            continue;
        }
        if (!h.b) {
            h.b = b;
            LOG("[floor] held %llX guest %d: original rebound", static_cast<unsigned long long>(it->first), h.owner);
            PublishSaveView();
        }
        if (action == HeldAction::drop) {
            const auto claim = *h.deferred_drop;
            const int owner = h.owner;
            ++it;  // HostDrop erases the current reservation
            const char* why = "";
            const auto result = HostDrop(mgr, owner, claim, &why);
            LOG("[floor] deferred drop %llX: %s%s", static_cast<unsigned long long>(claim.host_id), ResultName(result), why);
            continue;
        }
        if (it->second.on_slot) {  // on the guest's body
            if (Rd<void*>(b, kSlot) == it->second.on_slot) {
                if (it->second.b != b) it->second.b = b, PublishSaveView();
                ++it;
                continue;
            }
            LOG("[floor] held %llX (guest %d) left the body's slot (%s): hidden where it is again",
                static_cast<unsigned long long>(it->first), it->second.owner,
                Rd<void*>(b, kSlot) ? "now in another slot" : "loose");
            it->second.on_slot = nullptr;
        }
        if (it->second.b != b) {
            it->second.b = b;
            PublishSaveView();  // the save view and the tag filter go by the record's address
        }
        game::ClearStaleEntityFlag(b);
        // Probe (2026-12-11, owner: a piece's cargo tags stay where it lay after a guest takes it, though the model
        // is hidden and out of the world index): which label lists still hold the held record.
        if (const unsigned m = game::LabelListsHolding(mgr, b); m != it->second.labels) {
            static int s_label_logs = 0;
            if (s_label_logs++ < 60)
                LOG("[floor] held %llX (guest %d): in label list(s) %s%s%s%s%s (B %p, state %u, entity %p)",
                    static_cast<unsigned long long>(it->first), it->second.owner, m ? "" : "none",
                    m & 1 ? "+70 " : "", m & 2 ? "+F0 " : "", m & 4 ? "+110 " : "", m & 8 ? "+100 " : "", b,
                    Rd<std::uint8_t>(b, kState), EntityOf(b));
            it->second.labels = m;
        }
        // On the guest's back (test 2026-12-13 17:58, owner: "tag most likely doesnt have where to go after cargo
        // vanishes to guest back ... needs to exist for host even if its in guest back"): the hidden record follows
        // the guest, so its order marker and scans point at the guest, not at where it lay. Saves and a disconnect
        // still use where it was taken (RestoreSpot).
        if (const GuestPose& gp = g_guest_pose[it->second.owner]; gp.have && !it->second.stored) {
            WorldTransform t = TransformOf(it->second.taken_at);
            t.pos[0] = gp.pose.pos[0], t.pos[1] = gp.pose.pos[1], t.pos[2] = gp.pose.pos[2] + kOnBackHeight;
            WorldTransform at{};
            game::ReadMemory(static_cast<char*>(b) + kTransform, &at, sizeof(at));
            if (Dist(at.pos, t.pos) > 0.3) {
                CallSetTransform(b, &t);
                if (!it->second.on_back) {
                    it->second.on_back = true;
                    LOG("[floor] held %llX (guest %d) now follows the guest's back (%.2f %.2f %.2f)",
                        static_cast<unsigned long long>(it->first), it->second.owner, t.pos[0], t.pos[1], t.pos[2]);
                }
            }
        }
        if (!RecordHidden(b)) {
            HideRecord(b, true);
            LOG("[floor] held %llX (guest %d) was visible or in the world index again (entity %p): hidden, out of the "
                "index", static_cast<unsigned long long>(it->first), it->second.owner, EntityOf(b));
        }
        ++it;
    }
    for (auto it = g_used_up.begin(); it != g_used_up.end();) {
        void* b = ById(mgr, it->first);
        if (!b || Rd<void*>(b, kSlot)) {
            it = g_used_up.erase(it);
            continue;
        }
        if (!RecordHidden(b)) HideRecord(b, true);
        ++it;
    }
    // 4. The loose pieces, read once (B+0x40 under the lock: the live physics position, spec (2)); then each served
    // guest's view of them.
    std::vector<Loose> loose;
    for (void* b : LiveList(mgr)) {
        Rec r;
        std::uint32_t name = 0;
        if (!ReadRec(b, &r) || !Shareable(mgr, b, r, &name)) continue;
        const std::uint64_t id = r.At<std::uint64_t>(kId);
        if (Caught(mgr, b) && !std::exchange(g_hooked[id], now))
            LOG("[floor] your sticky gun has %llX%s", static_cast<unsigned long long>(id), g_held.count(id) ? ", which a guest holds" : "");
        if (g_held.count(id) || g_used_up.count(id)) continue;
        loose.push_back({id, b, name, r.At<std::uint64_t>(kMission) != 0, r.At<std::uint64_t>(kMission), PlaceOf(r)});
    }
    HostHooked(mgr, now);
    // What is on your trucks, by the truck's place.
    if (now - g_bed_ids_ms >= 250) g_bed_ids_ms = now, g_bed_ids = BedRecords(mgr);
    std::erase_if(g_bed_places, [](const auto& p) { return !BedOf(p.first); });
    for (const auto& bed : g_beds)
        if (!bed.copy) g_bed_places[bed.node].Update(bed.pos);
    const std::size_t on_floor = loose.size();
    for (const std::uint64_t id : g_bed_ids) {
        void* b = ById(mgr, id);
        Rec r;
        std::uint32_t name = 0;
        if (g_held.count(id) || g_used_up.count(id) || !ReadRec(b, &r) || !ShareableOnBed(mgr, b, r, &name)) continue;
        const auto* bed = BedOf(Rd<void*>(r.At<void*>(kSlot), 8));
        const auto at = bed ? g_bed_places.find(bed->node) : g_bed_places.end();
        if (at == g_bed_places.end()) continue;  // the copy of another player's truck: it goes when they do
        loose.push_back({id, b, name, r.At<std::uint64_t>(kMission) != 0, r.At<std::uint64_t>(kMission), PlaceOf(r), true, bed->bike});
        std::memcpy(loose.back().place.pos, at->second.told, sizeof(at->second.told));
    }
    static std::size_t s_on_beds = 0;
    if (const std::size_t n = loose.size() - on_floor; n != s_on_beds)
        s_on_beds = n, LOG("[floor] %zu piece(s) on your truck(s) are shared with the guests", n);
    // How far from you your game still has cargo lying: the guest's 500 m (KeepAside) rests on it.
    static ULONGLONG s_reach_ms = 0;
    static double s_reach = 0;
    if (now - s_reach_ms >= 5000) {
        s_reach_ms = now;
        double far_m = 0;
        for (const Loose& l : loose) far_m = std::max(far_m, Dist(l.place.pos, g_me));
        if (std::fabs(far_m - s_reach) >= 50)
            s_reach = far_m, LOG("[floor] cargo lies in your world up to %.0f m from you (%zu pieces)", far_m, loose.size());
    }
    for (int slot = 1; slot <= 3; ++slot)
        if (g_views[slot].served) PollView(mgr, slot, g_views[slot], loose);
    // 5. Each guest's claims, each req once (after every view's poll: a take clears the piece from every view).
    for (int slot = 1; slot <= 3; ++slot) {
        GuestView& v = g_views[slot];
        if (!v.served) continue;
        for (const net::FloorClaim& c : v.claims_in) {
            if (!v.ledger.Handled(c.req)) HostClaim(mgr, slot, c, now);
            else v.ledger.Touch(c.req, now);  // not answered on its side yet: answer again
        }
        v.claims_in.clear();
        ++v.polls;
    }
    HostOwners(mgr, now);
    g_loose_ids.clear();
    for (const auto& piece : loose)
        if (!piece.bed && g_owner.count(piece.id) && !g_held.count(piece.id) && !g_used_up.count(piece.id))
            g_loose_ids[piece.id] = {piece.place.pos[0], piece.place.pos[1], piece.place.pos[2]};
    g_first_poll_after_load = false;
}

// Where a lost parcel of yours goes, 0 for any other piece. The orders are searched once per parcel, and again every 5 s while unknown.
struct LostTo {
    std::uint32_t dest = 0;
    ULONGLONG asked = 0;
};
std::unordered_map<std::uint64_t, LostTo> g_lost_to;
std::uint32_t LostDest(std::uint64_t link, ULONGLONG now) {
    if (!posts::OwnLostParcel(link)) return 0;
    LostTo& to = g_lost_to[link & kLinkMask];
    if (!to.dest && (!to.asked || now - to.asked >= 5000)) {
        to.asked = now, to.dest = orderlog::LostDestination(link);
        if (to.dest) LOG("[floor] lost order %016llX goes to station %X: the guests are told", static_cast<unsigned long long>(link & kLinkMask), to.dest);
    }
    return to.dest;
}

void HostPublish(ULONGLONG now) {
    static ULONGLONG s_full_log = 0;
    for (int slot = 1; slot <= 3; ++slot) {
        GuestView& v = g_views[slot];
        if (!v.served || v.polls < 2) continue;  // the debounce has not seen the floor twice yet
        net::Ground g;
        for (int i = 0; i < 3; ++i) g.center[i] = static_cast<float>(v.center[i]);
        g.radius = static_cast<float>(kGuestRadius);
        g.results = v.ledger.Results(now);
        std::size_t held = 0;
        for (const auto& [id, h] : g_held) {  // only its own: another guest's held piece is off this guest's floor
            if (h.owner != slot) continue;
            net::GroundEntry e;
            e.host_id = id, e.name = h.name, e.place = h.taken_at, e.link = h.link, e.dest = LostDest(h.link, now);
            e.flags = net::kGroundHeldByGuest | (h.stored ? net::kGroundStored : 0) | (h.mission ? net::kGroundMission : 0);
            if (h.mission)
                if (auto* receipt = g_host_receipts.Find(id, h.link, h.name)) e.guest_key = receipt->ticket;
            g.entries.push_back(e);
            ++held;
        }
        std::vector<std::pair<double, net::GroundEntry>> floor;
        for (const auto& [id, p] : v.ground) {
            if (!p.presence.present) continue;
            net::GroundEntry e;
            e.host_id = id, e.name = p.name, e.place = p.place, e.link = p.link, e.dest = LostDest(p.link, now);
            e.flags = static_cast<std::uint8_t>((p.mission ? net::kGroundMission : 0) |
                                                (p.guest_placed ? net::kGroundGuestPlaced : 0) | (p.bed ? net::kGroundStored | (p.bike ? net::kGroundBike : 0) : 0));
            if (g_loose_ids.count(id)) g_owner.at(id).Label(e, slot, v.conn);
            if (p.mission)
                if (auto* receipt = g_host_receipts.Find(id, p.link, p.name)) e.guest_key = receipt->ticket;
            floor.push_back({p.dist, e});
        }
        std::sort(floor.begin(), floor.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& [d, e] : floor) {
            if (g.entries.size() >= net::kGroundMax) {
                // Full: the radius shrinks to the first piece left out, so the guest puts nothing away beyond it.
                g.radius = static_cast<float>(std::min(kGuestRadius, d));
                if (now - s_full_log >= 10000) {
                    s_full_log = now;
                    LOG("[floor] guest %d's snapshot full: %zu pieces, sent the nearest %zu (radius %.0f m)", slot,
                        floor.size() + held, net::kGroundMax, g.radius);
                }
                break;
            }
            g.entries.push_back(e);
        }
        session::PublishGround(slot, g);
    }
}

// A guest leaves (spec "Edge cases"): each record it held goes back on the ground at its body's last pose, 0.5 m in
// front and 0.3 m up (or where it was taken, without a pose).
WorldTransform RestoreSpot(const Held& h) {
    WorldTransform t = TransformOf(h.taken_at);
    // At the guest's last spot only if it is in this world's loaded ground near the host; otherwise where taken.
    const GuestPose& gp = g_guest_pose[h.owner >= 1 && h.owner <= 3 ? h.owner : 0];
    if (gp.have && Dist(gp.pose.pos, g_me) <= kGuestRadius) {
        double f[3];
        Fwd(gp.pose, f);
        for (int i = 0; i < 3; ++i) t.pos[i] = gp.pose.pos[i] + 0.5 * f[i];
        t.pos[2] += 0.3;
    }
    return t;
}

// Context L: what the guest that left (or loads this world anew) held lies on the floor again where it stood. Its own copies are gone
// with the copy of the world it played in; after a short drop of the line it gives them up itself (GuestRestoreLocked). Kept hidden
// or deleted here, as with two worlds, the pieces were nobody's. Body detaches run after the manager lock is released.
void HostRestore(void* mgr, ULONGLONG) {
    CacheStash(mgr);
    int n = 0;
    for (auto it = g_held.begin(); it != g_held.end();) {
        if (g_restore_owner && it->second.owner != g_restore_owner) {
            ++it;
            continue;
        }
        const std::uint64_t id = it->first;
        const Held h = it->second;
        void* b = ById(mgr, id);
        const HeldIdentity live = IdentityOf(b);
        void* slot = b ? Rd<void*>(b, kSlot) : nullptr;
        const bool same = h.b && ResolveHeld({id, h.name, ExpectedLink(h, b, live.link)}, live, slot && slot != h.on_slot, false) == HeldAction::bind;
        g_host_receipts.Forget(id);
        it = g_held.erase(it);
        if (!same) {  // not in this world now: it comes back with its save, on the ground
            LOG("[floor] guest %d left: held %llX is gone or in a slot: left as it is", h.owner, static_cast<unsigned long long>(id));
            continue;
        }
        WorldTransform t = RestoreSpot(h);
        // Not one who loads this world anew, and takes it up again.
        if (const unsigned bit = 1u << h.owner; !(g_views_anew & bit) && !(session::FloorGuests() & bit))
            g_left_pieces.push_back({id, h.owner, {t.pos[0], t.pos[1], t.pos[2]}});
        double x = 0, y = 0;
        SpreadOut(n++, &x, &y);
        t.pos[0] += x, t.pos[1] += y;
        if (slot) g_off_body.push_back({id, PieceMove::down, true, t, false, "the guest left", slot, {id, t, false, h.link, true}});
        else ShowHeld(id, b, t, "the guest that held it left");
    }
}

void PublishGuestView(std::unordered_map<const void*, ViewEntry>& v, std::vector<const void*>& no_tags,
                      std::vector<std::uint64_t>& no_markers);

// Game thread: what the save view rewrites now. Host: the held records and where each would be given back. Guest: its
// mirrors (published after each poll and each create, so a save sees a new mirror at most one frame late).
void PublishSaveView() {
    std::unordered_map<const void*, ViewEntry> v;
    // A guest keeps nothing of its visit, so what it carries is in this save or nowhere: left out, it was gone for good after a
    // death of the host (its record never came back).
    std::vector<const void*> no_tags;  // hidden where they lay: no floating tag either (issue #34)
    std::vector<std::uint64_t> no_markers;  // another player carries them: no order's marker
    for (const auto& [id, h] : g_held)
        if (h.b) {
            v[h.b] = {id, RestoreSpot(h), false, h.link, true};
            no_markers.push_back(id);
            if (!h.on_slot) no_tags.push_back(h.b);  // on the body: its tag may show there (the owner: on a scan)
        }
    // Keep the recovery entry across DROP and the pause before terminal commit.
    auto preserve = [&](const ViewEntry& entry) {
        if (entry.recover && g_mgr)
            if (void* record = ById(g_mgr, entry.id)) v[record] = entry;
    };
    for (const auto& move : g_off_body) preserve(move.recovery);
    for (const auto& hand : g_host_handins) preserve(hand.recovery);
    PublishGuestView(v, no_tags, no_markers);
    game::SetUnlabelled(std::move(no_tags));
    game::SetUnmarked(std::move(no_markers));
    AcquireSRWLockExclusive(&g_view_lock);
    g_view.swap(v);
    ReleaseSRWLockExclusive(&g_view_lock);
    static int s_logged = 0;
    if (const int n = g_body_records_left_out.exchange(0); n && s_logged++ < 50)
        LOG("[floor] save view: %d record(s) of the copies (their boots, cargo shown on them) left out of the save", n);
    if (const int n = g_view_rewrites.exchange(0); n && s_logged++ < 50)
        LOG("[floor] save view: %d record(s) rewritten in the save (held or put away: as ground pieces; mirrors you "
            "made, ordinary pieces a guest holds: left out)", n);
}

// ---- Guest ----
enum class Origin { adopted, created };
enum class MState { creating, ground, held, away, gone, bed };  // bed: on a truck here, as the host's is on its own
const char* StateName(MState s) {
    switch (s) {
    case MState::creating: return "creating";
    case MState::ground: return "ground";
    case MState::held: return "held";
    case MState::away: return "away";
    case MState::gone: return "gone";
    case MState::bed: return "on a truck";
    }
    return "?";
}
struct Mirror {
    std::uint64_t host_id = 0, local_id = 0;  // local_id 0: not requested yet
    bool stored = false;
    bool asked = false;  // AskAgain, since the host last held it for you
    GuestCarry carry;
    ULONGLONG store_retry = 0;
    std::uint32_t ticket = 0;
    void* b = nullptr;
    Origin origin = Origin::created;
    MState state = MState::creating;
    net::GroundEntry entry;        // the newest snapshot entry
    bool in_snapshot = false;
    WorldTransform stash_saved{};  // where it lay when put away
    Debounce in_slot;              // in a carrier slot (not the stash), settled over 2 polls
    SettleTimer settle;            // armed at a drop: one SETTLE once the piece lies still
    double last_pos[3] = {};
    ULONGLONG still_since = 0;
    ULONGLONG create_ms = 0, retry_ms = 0, unstash_retry_ms = 0;
    int create_tries = 0;
    // Wear (protocol 15): the case / contents last agreed with the host; a change here goes to the host (WEAR), a
    // change in the snapshot is written here. After a WEAR, the snapshot is not applied until wear_hold.
    float wear_case = 0, wear_contents = 0;
    bool wear_known = false;
    ULONGLONG wear_hold = 0;
    // On a truck: when it is next told that you loaded it, and when your copy is next moved; it is out of sight, off a truck.
    ULONGLONG load_retry = 0, bed_retry = 0;
    bool bed_aside = false;
    WorldTransform off_at{};    // where it came off the truck: kept there, unseen, until it is put away (HoldOffBed)
    double off_fell = 0;        // how far it got from there at most, and how often the game showed it again
    int off_shown = 0;
    void* bed = nullptr;  // that truck's carrier node
    ULONGLONG caught_ms = 0;               // your sticky gun had it then
    bool caught = false, give_up = false;  // your sticky gun pulls it in; the host refused it meanwhile
};
// Requests not seen in 3 s, by local id -> the host piece they were for. A late one (test 2026-12-13 18:22: all four
// of a guest's requests showed up 12-22 s late, after both tries were given up, and were deleted as strays, so the
// host's dropped piece never showed) becomes that piece's mirror if it still needs one; otherwise it is deleted.
std::unordered_map<std::uint64_t, std::uint64_t> g_abandoned;
std::vector<std::uint64_t> g_to_delete;
// Your hand-ins (NoteHandedIn, from the Put hook on any thread): record id and terminal, taken by the guest's poll.
std::mutex g_handed_mu;
std::vector<std::pair<std::uint64_t, std::uint32_t>> g_handed_in;  // mirror ids deleted after the unlock  // requests not seen in 3 s: a late one is deleted when it shows
std::unordered_map<std::uint64_t, Mirror> g_mirrors;  // by host id
std::uint32_t g_opened_terminal = 0;  // NoteTerminalOpened (0: none), under g_handed_mu, taken by the guest's poll
std::vector<std::uint64_t> g_offered;  // with it: the records your own game can hand in there
// Copies of host pieces that the host's game handed in: out of your carriers and deleted after the unlock.
std::vector<std::uint64_t> g_delivered;
struct Refused {
    std::uint64_t id;
    std::uint32_t name;
    double pos[3];
    bool order;  // cargo of an order of your own game: only out of sight, deleting it fails that order
};
std::vector<Refused> g_refused;
// The host's mission pieces (order or lost cargo, B+0x28) that this world has no matching piece of: no mirror is made
// for them (issue #31: a made mirror is plain cargo, without the order, so its terminal does not take it). Logged once
// each; cleared with the maps.
std::unordered_set<std::uint64_t> g_mission_not_made;
std::unordered_map<std::uint64_t, std::uint64_t> g_by_local;
// NEW_DROP (2026-12-10): the guest's own pieces it puts down go to the host's floor. A record that left the player's
// carriers (g_carried_prev / g_carried_now) is watched until it lies loose and still for kOwnDropStillMs, then claimed
// once.
struct OwnDrop {
    std::uint64_t id;
    ULONGLONG since, still_since;
    double pos[3];
};
std::vector<OwnDrop> g_own_drops;
// Claimed once per connection: where each lay and its name when sent, so the host's piece can still be matched to it
// once it is in this player's carriers again (picked up before the snapshot showed the host's piece).
struct OwnSent {
    double pos[3];
    std::uint32_t name;
};
std::unordered_map<std::uint64_t, OwnSent> g_own_sent;
// Cargo lying in the guest's own world that the host's floor does not have (GuestExtras): by local id.
struct Extra {
    double pos[3];
    std::uint32_t name;
    ULONGLONG since;
    bool aside = false;  // hidden and out of the world index: it cannot be seen or picked up
    bool on_host = false;  // a story parcel the host carries: it follows the host
    WorldTransform home{};  // on_host: where it lay
};
std::unordered_map<std::uint64_t, Extra> g_extra;
std::unordered_set<std::uint64_t> g_was_in_slot;            // records seen in a carrier (not a MULE's): somebody's cargo
std::unordered_map<std::uint64_t, OwnSent> g_own_picked;    // extras you picked up while the host was far away
std::unordered_set<std::uint64_t> g_on_mule;                // ids seen in a MULE's carrier
ULONGLONG g_extras_ms = 0;
// Visiting: every piece of the host's world as it was copied (LeaveCopies). Its number is the same in the host's game, as long as it lives.
std::unordered_set<std::uint64_t> g_copied;
constexpr ULONGLONG kExtraWaitMs = 5000;                    // the host's list may name it meanwhile
constexpr ULONGLONG kOwnDropStillMs = 700, kOwnDropWaitMs = 8000;
ClaimBook g_book;
net::Ground g_snap;
bool g_snap_new = false;
bool g_elsewhere = false;             // guest: the host is on another continent, so its floor is not this one
std::uint16_t g_area_here = 0xFFFF;  // B+0x80 of the nearest loose local piece (for the verify line)
ULONGLONG g_drift_log_ms = 0, g_refused_log_ms = 0;
int g_corrections_logged = 0;

// The guest's part of the save view: a mirror it made is left out of the save unless it carries it (a piece it took,
// granted by the host); its own piece put away (adopted, away) is saved where it lay.
void PublishGuestView(std::unordered_map<const void*, ViewEntry>& v, std::vector<const void*>& no_tags,
                      std::vector<std::uint64_t>& no_markers) {
    for (const auto& [hid, m] : g_mirrors) {
        if (!m.b || !m.local_id) continue;
        if (m.state == MState::away) no_tags.push_back(m.b), no_markers.push_back(m.local_id);
        if (m.origin == Origin::created && m.state != MState::held)
            v[m.b] = ViewEntry{m.local_id, {}, true};
        else if (m.origin == Origin::adopted && m.state == MState::away)
            v[m.b] = ViewEntry{m.local_id, m.stash_saved, false};
    }
    for (const auto& [id, x] : g_extra)  // following the host: saved where it lay
        if (void* b = (x.aside || x.on_host) && g_mgr ? ById(g_mgr, id) : nullptr; b && !Rd<void*>(b, kSlot)) {
            if (x.on_host) v[b] = ViewEntry{id, x.home, false};
            if (x.aside) no_tags.push_back(b), no_markers.push_back(id);
        }
}

bool SaveViewIn() { return g_save_view; }

// The host's order piece the guest carries: linked to the guest's own copy of the order while it is in progress there
// (protocol 17, GroundEntry::link), so it looks and counts as that order's cargo (owner, test 2026-12-13 17:58: "when
// he carries it its not golden, its sillver"). Unlinked again when it leaves the guest's hands (a plain copy on the
// floor: putting a linked copy away could fail the guest's order, as on 2026-12-11 20:34).
// The game's first pick-up step ran before the link was on (kPicked, up to one poll earlier), so your order was not told:
// it runs again, now with the link (2026-12-23 00:49:41, the gauges; docs/re/posts-sync.md).
// Never a lost parcel's: its order number is per save, and the guest's order with that number is for another parcel
// (test 2026-12-20 00:39).
constexpr std::uint32_t kPicked = 0x100, kPickShown = 0x200;  // B+0xE8: told to the missions, the pick-up message shown
constexpr std::uint32_t kNoPick = 0x20000;                   // B+0xEC: the first pick-up step skips this record
// The first pick-up step takes the manager lock itself: under ours the guest's game thread waited on itself (freeze
// 2026-12-23 01:18:22, LinkHeld -> CallFirstPick -> lock wait, as MakeEntity on 2026-12-13). So it runs only unlocked.
void TellPickedNow(void* b) {
    auto* flags = reinterpret_cast<std::uint32_t*>(static_cast<char*>(b) + kFlags);
    constexpr std::uint32_t kDone = kPicked | kPickShown;
    // Not run yet: the game does it itself, with the link on. Unlinked meanwhile (out of your hands): nothing to tell.
    if (!Get().baggage_first_pick || (*flags & kDone) != kDone || (Rd<std::uint32_t>(b, kFlags2) & kNoPick) ||
        !Rd<std::uint64_t>(b, kMission)) return;
    *flags &= ~kPicked;
    CallFirstPick(b);
    LOG("[floor] %llX: your order is told you picked it up%s", static_cast<unsigned long long>(Rd<std::uint64_t>(b, kId)),
        (*flags & kPicked) ? "" : " (NOT taken by the game)");
}
}  // namespace
bool CountPick(void* b) {
    if (!b || !Get().baggage_first_pick || !Rd<std::uint64_t>(b, kMission) || (Rd<std::uint32_t>(b, kFlags2) & kNoPick)) return false;
    auto* flags = reinterpret_cast<std::uint32_t*>(static_cast<char*>(b) + kFlags);
    if (*flags & kPicked) return false;
    *flags |= kPickShown;  // no pick-up message: it is not on you
    CallFirstPick(b);
    return (*flags & kPicked) != 0;
}
namespace {
void TellPicked(Mirror& m) {
    if (!g_lock_held) return TellPickedNow(m.b);
    const std::uint64_t id = Rd<std::uint64_t>(m.b, kId);
    if (std::find(g_pick_later.begin(), g_pick_later.end(), id) == g_pick_later.end()) g_pick_later.push_back(id);
}
void PickLater(void* mgr, ULONGLONG) {
    std::vector<std::uint64_t> ids;
    ids.swap(g_pick_later);
    for (const std::uint64_t id : ids)
        if (void* b = ById(mgr, id)) TellPickedNow(b);
}
void LinkHeld(Mirror& m, bool held) {
    if (!m.b || !m.entry.link || posts::PerSaveOrder(m.entry.link) || m.origin != Origin::created) return;
    auto* field = reinterpret_cast<std::uint64_t*>(static_cast<char*>(m.b) + kMission);
    if (held && *field == 0 && orderlog::Taken(m.entry.link & kLinkMask)) {
        *field = m.entry.link;
        m.carry.link = *field;
        LOG("[floor] mirror %llX (local %llX): linked to your order %016llX while you carry it",
            static_cast<unsigned long long>(m.host_id), static_cast<unsigned long long>(m.local_id), m.entry.link);
        TellPicked(m);
    } else if (!held && *field == m.entry.link) {
        *field = 0;
        LOG("[floor] mirror %llX (local %llX): unlinked from your order (out of your hands)",
            static_cast<unsigned long long>(m.host_id), static_cast<unsigned long long>(m.local_id));
    }
}
void SetState(Mirror& m, MState s, const char* why) {
    if (m.state == s) return;
    if (s == MState::held) {
        LinkHeld(m, true);
        m.carry = {Rd<std::uint64_t>(m.b, kMission)};
    }
    else if ((m.state == MState::held || m.state == MState::bed) && (s == MState::ground || s == MState::away)) LinkHeld(m, false);  // not gone: used up
    LOG("[floor] mirror %llX (local %llX, %s): %s -> %s%s%s", static_cast<unsigned long long>(m.host_id),
        static_cast<unsigned long long>(m.local_id), m.origin == Origin::adopted ? "adopted" : "created",
        StateName(m.state), StateName(s), *why ? ": " : "", why);
    m.state = s;
    m.in_slot = Debounce{s == MState::held || s == MState::bed, 0};
}

// Guest step 8: a requested mirror found by its id within 3 s; otherwise "dropped" (quota or unknown name), asked
// again once after 5 s, then given up.
void OpenTake(Mirror& m, ULONGLONG now);

std::uint8_t CarrierOf(void* slot) {
    return slot ? Rd<std::uint8_t>(Rd<void*>(slot, 8), 0x10) : 0;
}

void Verify(void* mgr, Mirror& m, ULONGLONG now) {
    if (m.state != MState::creating || !m.local_id) return;
    if (void* b = ById(mgr, m.local_id)) {
        Rec r;
        ReadRec(b, &r);
        const WorldTransform t = TransformOf(r);
        m.b = b;
        LOG("[floor] verified %llX (host %llX) after %llu ms: state %u, area %04X (here %04X), entity %p, case %.1f "
            "contents %.1f amount %.1f, pos %.2f %.2f %.2f", static_cast<unsigned long long>(m.local_id),
            static_cast<unsigned long long>(m.host_id), now - m.create_ms, r.At<std::uint8_t>(kState),
            r.At<std::uint16_t>(kArea), g_area_here, r.At<void*>(kEntity), r.At<float>(kCase),
            r.At<float>(kContents), r.At<float>(kAmount), t.pos[0], t.pos[1], t.pos[2]);
        WriteSaved(b, m.entry.place, "a mirror just made");
        ProbeSavedFields(b, "a mirror just made");
        for (int i = 0; i < 3; ++i) m.last_pos[i] = t.pos[i];
        m.still_since = now;
        void* slot = r.At<void*>(kSlot);
        const auto carrier = CarrierOf(slot);
        const bool carried = slot && slot != g_stash_slot && carrier != 7 && carrier != 9;
        SetState(m, carried ? MState::held : MState::ground, "verified");
        if (carried) OpenTake(m, now);  // picked up before it was seen: the host must still give its piece
        return;
    }
    if (now - m.create_ms < 3000) return;
    g_by_local.erase(m.local_id);
    g_abandoned[m.local_id] = m.host_id;  // a late (not dropped) request: adopted or deleted when it shows
    if (m.create_tries < 2) {
        LOG("[floor] create %llX (host %llX) dropped (quota or unknown name): asked again in 5 s (category 0 used %u "
            "/ cap %u, free indices %d)", static_cast<unsigned long long>(m.local_id),
            static_cast<unsigned long long>(m.host_id), Rd<std::uint16_t>(mgr, kQuotaUsed),
            Rd<std::uint16_t>(mgr, kQuotaCap), Rd<std::int32_t>(mgr, kFreeIndices));
        m.local_id = 0;
        m.retry_ms = now + 5000;
    } else {
        LOG("[floor] create %llX (host %llX) dropped again (quota or unknown name): given up",
            static_cast<unsigned long long>(m.local_id), static_cast<unsigned long long>(m.host_id));
        m.local_id = 0;
        SetState(m, MState::gone, "never made");
    }
}

// Opens a claim for this mirror, with where its record lies now and its wear. Nothing if the newest open claim for
// the piece is already this op (the session repeats open claims by itself).
bool OpenClaimFor(Mirror& m, net::ClaimOp op, ULONGLONG now, std::uint32_t terminal = 0, const double* at = nullptr) {
    net::ClaimOp last;
    if (g_book.LastOpen(m.host_id, &last) && last == op) return false;
    net::FloorClaim c;
    c.op = op;
    c.terminal = terminal;
    c.host_id = m.host_id;
    c.guest_key = static_cast<std::uint32_t>(m.local_id);
    c.name = m.entry.name;
    if ((op == net::ClaimOp::take || op == net::ClaimOp::store) && !m.ticket && g_receipts_enabled && m.origin == Origin::created &&
        m.entry.link && Rd<std::uint64_t>(m.b, kMission) == m.entry.link) {
        std::uint32_t ticket = 0;
        if (crypto::Random({reinterpret_cast<std::uint8_t*>(&ticket), sizeof(ticket)})) {
            ticket &= ~kRestore;
            m.ticket = c.terminal = ticket ? ticket : 1u;
            g_guest_receipts.Put({m.host_id, {m.local_id, m.entry.link, m.entry.name}, m.ticket});
        }
    }
    // A STORE retry must advertise the same receipt if the first packet
    // was lost. A withdrawal is still the same transfer.
    if (op == net::ClaimOp::take || op == net::ClaimOp::store) c.terminal = m.ticket;
    if ((op == net::ClaimOp::drop || op == net::ClaimOp::gone) && m.ticket) {
        g_guest_receipts.Forget(m.host_id, m.ticket);
        m.ticket = 0;
    }
    Rec r;
    c.place = ReadRec(m.b, &r) ? PlaceOf(r) : m.entry.place;  // no record here: as the host last sent it
    if (at) std::memcpy(c.place.pos, at, sizeof(c.place.pos));
    const std::uint32_t req = g_book.Open(c, now);
    LOG("[floor] %s req %u sent for %llX (local %llX) at %.2f %.2f %.2f", OpName(op), req,
        static_cast<unsigned long long>(m.host_id), static_cast<unsigned long long>(m.local_id), c.place.pos[0],
        c.place.pos[1], c.place.pos[2]);
    return true;
}
void OpenTake(Mirror& m, ULONGLONG now) { OpenClaimFor(m, net::ClaimOp::take, now); }

// Wear on a lying mirror (protocol 15). A change of 1% (at least 1) since the agreed values is this game's (a shot,
// a fall, the repair spray: up to the host as WEAR); smaller drifts (timefall wear runs in both games) are not sent.
// Otherwise the host's values from the snapshot are written onto the record. Tested 2026-12-12: a bullet takes 15.8
// of 1100 contents, the spray raises the case to its full 900 in 0.5 s steps.
bool WearMoved(float was, float now) { return std::fabs(now - was) >= std::max(1.0f, std::fabs(was) * 0.01f); }
void WearStep(Mirror& m, void* b, ULONGLONG now) {
    Rec r;
    if (!ReadRec(b, &r)) return;
    const float c = r.At<float>(kCase), k = r.At<float>(kContents);
    if (!m.wear_known) {
        m.wear_case = c, m.wear_contents = k, m.wear_known = true;
        return;
    }
    if (WearMoved(m.wear_case, c) || WearMoved(m.wear_contents, k)) {
        if (!OpenClaimFor(m, net::ClaimOp::wear, now)) return;  // one open at a time: sent again on the next poll
        LOG("[floor] your wear on %llX to the host: case %.1f -> %.1f, contents %.1f -> %.1f",
            static_cast<unsigned long long>(m.host_id), m.wear_case, c, m.wear_contents, k);
        m.wear_case = c, m.wear_contents = k, m.wear_hold = now + 3000;
        return;
    }
    if (now < m.wear_hold || !m.in_snapshot) return;
    const float hc = m.entry.place.case_life, hk = m.entry.place.contents_life;
    const bool set_c = hc >= 0 && std::fabs(hc - c) >= 0.5f, set_k = hk >= 0 && std::fabs(hk - k) >= 0.5f;
    if (!set_c && !set_k) return;
    char* rec = static_cast<char*>(b);
    if (set_c) std::memcpy(rec + kCase, &hc, 4);
    if (set_k) std::memcpy(rec + kContents, &hk, 4);
    if (WearMoved(c, set_c ? hc : c) || WearMoved(k, set_k ? hk : k))
        LOG("[floor] host's wear on %llX written here: case %.1f -> %.1f, contents %.1f -> %.1f",
            static_cast<unsigned long long>(m.host_id), c, set_c ? hc : c, k, set_k ? hk : k);
    m.wear_case = set_c ? hc : c, m.wear_contents = set_k ? hk : k;
}

void ShowAside(void* b, const Extra& x) {
    if (x.on_host) CallSetTransform(b, &x.home);
    HideRecord(b, false);
}

void ShowExtra(std::uint64_t id, void* b, const char* why) {
    const auto it = g_extra.find(id);
    if (it == g_extra.end()) return;
    if (it->second.aside) {
        ShowAside(b, it->second);
        LOG("[floor] your world's %llX (name %08X) is shown again: %s", static_cast<unsigned long long>(id), it->second.name, why);
    }
    g_extra.erase(it);
}

// The host refused a piece you took: another player has it, so yours is a second one (2026-12-27 12:47:58: both had the first
// parcel). Out of your hands after the unlock (GuestRefused). One the game would use up on the way out stays.
bool GiveUpRefused(void* mgr, std::uint64_t host_id) {
    const auto it = g_mirrors.find(host_id);
    if (it == g_mirrors.end() || it->second.state != MState::held || it->second.stored || it->second.carry.waiting) return false;
    const Mirror& m = it->second;
    void* b = m.local_id ? ById(mgr, m.local_id) : nullptr;
    if (b && !Rd<void*>(b, kSlot) && m.caught) return it->second.give_up = true, false;  // once it has landed (GuestLocked)
    if (!b || !Rd<void*>(b, kSlot) || (Rd<std::uint32_t>(b, kFlags) & kConsumedOnDetach) == kConsumedOnDetach) return false;
    g_refused.push_back({m.local_id, m.entry.name, {m.last_pos[0], m.last_pos[1], m.last_pos[2]}, Rd<std::uint64_t>(b, kMission) != 0});
    g_guest_receipts.Forget(host_id, m.ticket);
    g_by_local.erase(m.local_id);
    g_mirrors.erase(it);
    return true;
}

// A piece of the copied world on a truck here has the host's number: it is the copy of the host's, as it lies.
bool AdoptOnBed(void* mgr, std::uint64_t id, const net::GroundEntry* e, ULONGLONG now) {
    void* b = visit::Here() && g_copied.count(id) && !g_by_local.count(id) && !g_mirrors.count(id) ? ById(mgr, id) : nullptr;
    Rec r;
    std::uint32_t name = 0;
    if (!b || !ReadRec(b, &r) || !ShareableOnBed(mgr, b, r, &name) || (e && e->name != name)) return false;
    Mirror m;
    m.host_id = m.local_id = id, m.b = b, m.origin = Origin::adopted, m.state = MState::bed, m.in_slot.state = true, m.still_since = now;
    if (e) m.entry = *e;
    else m.entry.host_id = id, m.entry.name = name, m.entry.link = r.At<std::uint64_t>(kMission), m.entry.place = PlaceOf(r);
    std::memcpy(m.last_pos, m.entry.place.pos, sizeof(m.last_pos));
    LOG("[floor] %llX on the truck %08X here is the host's%s", static_cast<unsigned long long>(id), BedId(Rd<void*>(r.At<void*>(kSlot), 8)),
        e ? net::GroundOnBed(e->flags) ? ", on its truck too" : ", which is elsewhere now" : ", not in its list now");
    g_by_local[id] = id;
    g_mirrors[id] = m;
    return true;
}
ULONGLONG g_bed_scan_ms = 0;

void ApplySnapshot(void* mgr, ULONGLONG now) {
    const net::Ground& g = g_snap;
    for (const net::GroundResult& r : g.results) {
        if (r.result == net::ClaimResult::delivered) {  // told, not an answer; repeated for 5 s
            const auto it = g_mirrors.find(r.host_id);
            if (it == g_mirrors.end()) continue;
            Mirror& m = it->second;
            void* b = m.local_id ? ById(mgr, m.local_id) : nullptr;
            if (m.carry.waiting) b = nullptr;
            if (b) LinkHeld(m, false);
            // Cargo of an order of your own game stays: taking it away fails that order.
            const bool remove = b && Rd<std::uint64_t>(b, kMission) == 0;
            LOG("[floor] the host's game handed in %llX at your terminal: your copy %llX %s",
                static_cast<unsigned long long>(r.host_id), static_cast<unsigned long long>(m.local_id),
                remove ? "goes" : b ? "is cargo of your own order: kept" : "is gone already");
            if (remove) g_delivered.push_back(m.local_id);
            g_guest_receipts.Forget(r.host_id, m.ticket);
            g_by_local.erase(m.local_id);
            g_mirrors.erase(it);
            continue;
        }
        OpenClaim c;
        if (!g_book.Close(r, &c)) continue;
        const bool given_up = c.claim.op == net::ClaimOp::take && r.result == net::ClaimResult::refused && GiveUpRefused(mgr, r.host_id);
        LOG("[floor] %s req %u for %llX: %s%s", OpName(c.claim.op), r.req, static_cast<unsigned long long>(r.host_id),
                ResultName(r.result),
                r.result == net::ClaimResult::ok   ? ""
                : given_up                         ? " (yours goes out of your hands)"
                : c.claim.op == net::ClaimOp::take ? " (the piece stays in your hands)"
                : c.claim.op == net::ClaimOp::drop ? " (the host keeps its piece put away)"
                                                   : "");
    }
    for (const net::GroundEntry& e : g.entries) AdoptOnBed(mgr, e.host_id, &e, now);
    if (now - g_bed_scan_ms >= 1000) {
        g_bed_scan_ms = now;
        for (const std::uint64_t id : BedRecords(mgr)) AdoptOnBed(mgr, id, nullptr, now);
    }
    for (auto& [id, m] : g_mirrors) m.in_snapshot = false;
    std::vector<const net::GroundEntry*> need;
    for (const net::GroundEntry& e : g.entries) {
        auto it = g_mirrors.find(e.host_id);
        if (it != g_mirrors.end() && it->second.carry.waiting && !(e.flags & net::kGroundHeldByGuest) &&
            !g_book.HasOpen(e.host_id, net::ClaimOp::take) && !g_book.HasOpen(e.host_id, net::ClaimOp::store)) {
            // Positive evidence of a return to the host floor. An omitted
            // entry alone could mean range or truncation.
            g_by_local.erase(it->second.local_id);
            g_mirrors.erase(it);
            it = g_mirrors.end();
        }
        if (it == g_mirrors.end()) {
            if (e.link && (e.flags & net::kGroundMission)) {
                const auto* saved = g_guest_receipts.Find(e.host_id, e.link, e.name, e.guest_key);
                // Check the actual inventory before any adoption or create. A
                // different save may own identical cargo. Never relink that.
                bool carried = false;
                void *match = nullptr, *own = nullptr;
                for (auto id : g_carried_now) {
                    void* b = ById(mgr, id);
                    if (!b || g_own_picked.count(id) || (Rd<std::uint32_t>(b, kFlags) & 0xA) || !Rd<void*>(b, kSlot)) continue;
                    const auto link = Rd<std::uint64_t>(b, kMission);
                    if (link != e.link) continue;
                    const auto name = Rd<std::uint32_t>(Rd<void*>(b, kItem), kItemName);
                    if (name != e.name) continue;
                    carried = true;
                    if (!own && !g_by_local.count(id)) own = b;
                    if (saved && !g_by_local.count(id) && saved->piece.Matches(id, link, name, e.link, e.name)) match = b;
                }
                if (match && saved) {
                    if (e.flags & net::kGroundHeldByGuest) {
                        // The host accepted our ticket and still owns the original.
                        Mirror& m = g_mirrors[e.host_id];
                        m.host_id = e.host_id, m.local_id = saved->piece.local, m.b = match;
                        m.entry = e, m.in_snapshot = true, m.still_since = now;
                        m.origin = Origin::created, m.ticket = saved->ticket;
                        g_by_local[m.local_id] = m.host_id;
                        SetState(m, MState::held, "recovered saved mission ownership");
                    } else if (!g_book.HasOpen(e.host_id, net::ClaimOp::take) && g_book.Size() < ClaimBook::kOpenMax) {
                        net::FloorClaim claim;
                        claim.op = net::ClaimOp::take;
                        claim.host_id = e.host_id;
                        claim.guest_key = static_cast<std::uint32_t>(saved->piece.local);
                        claim.name = e.name;
                        claim.terminal = kRestore | saved->ticket;
                        claim.place = e.place;
                        g_book.Open(claim, now);
                        LOG("[floor] requesting saved mission piece %llX", static_cast<unsigned long long>(e.host_id));
                    }
                }
                // One parcel for a story order (the owner, 2026-12-27: check who has it, no second one): you carry yours, so it is the
                // host's too, and the host's goes out of sight as for any piece you take.
                if (own && !saved && !(e.flags & net::kGroundHeldByGuest) && !posts::PerSaveOrder(e.link) &&
                    Dist(e.place.pos, g_me) <= kSameParcelM) {
                    Mirror m;
                    m.host_id = e.host_id, m.local_id = Rd<std::uint64_t>(own, kId), m.b = own;
                    m.carry.link = e.link;
                    m.origin = Origin::adopted, m.state = MState::held, m.entry = e, m.in_snapshot = true;
                    std::memcpy(m.last_pos, e.place.pos, sizeof(m.last_pos));
                    m.still_since = now;
                    g_by_local[m.local_id] = m.host_id;
                    Mirror& placed = g_mirrors[m.host_id] = m;
                    LOG("[floor] host %llX is the order parcel you carry already (%llX): taking the host's, one for both",
                        static_cast<unsigned long long>(m.host_id), static_cast<unsigned long long>(m.local_id));
                    OpenTake(placed, now);
                }
                if (carried) continue;
            }
            if (!(e.flags & net::kGroundHeldByGuest)) need.push_back(&e);
            continue;
        }
        Mirror& m = it->second;
        m.entry = e, m.in_snapshot = true;
        const bool held_by_guest = (e.flags & net::kGroundHeldByGuest) != 0, on_bed = net::GroundOnBed(e.flags);
        if (m.b && on_bed && m.state == MState::held && !m.carry.waiting && OnBed(Rd<void*>(m.b, kSlot)) && !g_book.LastOpen(e.host_id, nullptr))
            SetState(m, MState::bed, "it is on the host's truck too");
        else if (m.b && held_by_guest && m.state == MState::bed) SetState(m, MState::held, "the host has it as yours");
        if (held_by_guest || !m.b) continue;
        const WorldTransform t = TransformOf(e.place);
        const bool settled = !Rd<void*>(m.b, kSlot) && m.in_slot.streak == 0;  // not being picked up right now
        if (m.state == MState::away) {
            if (now < m.unstash_retry_ms) continue;
            if (Unstash(m.local_id, m.b, t, "back on the host's floor")) SetState(m, MState::ground, "back on the floor");
            else m.unstash_retry_ms = now + 5000;
        } else if (m.state == MState::ground && settled && !on_bed && !m.bed_aside && !(e.flags & net::kGroundGuestPlaced) &&
                   now - m.still_since >= 2000) {
            const double d = Dist(m.last_pos, e.place.pos);
            if (d > 1.0) {  // asleep and more than 1 m off: to the host's spot (never while it moves: physics)
                CallSetTransform(m.b, &t);
                for (int i = 0; i < 3; ++i) m.last_pos[i] = t.pos[i];
                m.still_since = now;
                if (g_corrections_logged++ < 50)
                    LOG("[floor] moved %llX (local %llX) %.2f m to the host's spot", static_cast<unsigned long long>(m.host_id),
                        static_cast<unsigned long long>(m.local_id), d);
            }
        }
    }
    // Entries with no mirror: adopt a matching piece of this world, or make one.
    if (!need.empty()) {
        std::vector<Spot> entries, candidates;
        std::vector<void*> cand_b;
        std::vector<std::uint64_t> cand_id;
        for (const net::GroundEntry* e : need) {
            Spot s;
            s.name = e->name, s.mission = (e->flags & net::kGroundMission) != 0, s.order = s.mission ? e->link : 0;
            s.id = visit::Here() && g_copied.count(e->host_id) ? e->host_id : 0;
            // On the host's truck: never another piece that lies beside it here.
            if (net::GroundOnBed(e->flags))
                if (void* own = s.id ? ById(mgr, s.id) : nullptr; !own || Rd<void*>(own, kSlot)) s.name = 0;
            std::memcpy(s.pos, e->place.pos, sizeof(s.pos));
            entries.push_back(s);
        }
        double nearest = 1e30;
        for (void* b : LiveList(mgr)) {
            Rec r;
            std::uint32_t name = 0;
            if (!ReadRec(b, &r) || !Shareable(mgr, b, r, &name)) continue;
            const std::uint64_t id = r.At<std::uint64_t>(kId);
            if (g_by_local.count(id)) continue;
            // Order cargo of this world is never a mirror (2026-12-11 20:34, game over): each player's order cargo is
            // their own, even for the same order. The guest's own two pieces of its order lay near the host's two of
            // the same name; they were adopted as the host's, moved to the host's spot, and put away (stash, then gone)
            // when the host picked its own up: the guest's order failed. A host's order piece is not shown here.
            // World lost cargo (E8 bits 5 and 12) lies in every world: this world's copy is the host's piece's
            // mirror, so there is one piece for everyone (owner, 2026-12-12).
            const bool lost = (r.At<std::uint32_t>(kFlags) & kConsumedOnDetach) == kConsumedOnDetach;
            // This world's own order pieces are only the host's mirror when the guest itself dropped them (NEW_DROP
            // sent): never another piece of the same name (2026-12-11 20:34: the guest's order failed that way).
            // One parcel for both when it is the same story order's (the owner, 2026-12-26: each took one): the guest's own is then
            // the mirror. When the host takes it, the guest's is only put out of sight, so its order still has it.
            const auto order = r.At<std::uint64_t>(kMission);
            // A lost parcel with an order number of its own lacks those two bits (2026-12-26 23:15: the host's copy and this world's own
            // lay side by side, each player took one).
            const bool lost_order = posts::OwnLostParcel(order) && std::any_of(need.begin(), need.end(), [&](const net::GroundEntry* e) {
                return (e->flags & net::kGroundMission) && posts::OwnLostParcel(e->link) && e->name == name;
            });
            const bool same_order = order && !lost && !posts::PerSaveOrder(order) &&
                                    std::any_of(need.begin(), need.end(), [&](const net::GroundEntry* e) {
                                        return (e->flags & net::kGroundMission) && e->link == order && e->name == name;
                                    });
            const auto twin = !visit::Here() || !g_copied.count(id) ? need.end() : std::find_if(need.begin(), need.end(), [&](const net::GroundEntry* e) {
                return e->host_id == id && e->name == name;
            });
            if (order != 0 && !lost && !same_order && !lost_order && twin == need.end() && !g_own_sent.count(id)) continue;
            Spot s;
            s.name = name, s.mission = same_order || lost_order, s.order = same_order ? order : 0;
            if (twin != need.end()) s.id = id, s.mission = ((*twin)->flags & net::kGroundMission) != 0;
            const WorldTransform t = TransformOf(r);
            std::memcpy(s.pos, t.pos, sizeof(s.pos));
            if (const double d = Dist(s.pos, g_me); d < nearest) nearest = d, g_area_here = r.At<std::uint16_t>(kArea);
            candidates.push_back(s), cand_b.push_back(b), cand_id.push_back(id);
        }
        std::vector<bool> matched(need.size());
        for (const Match& mt : MatchPieces(entries, candidates)) {
            const net::GroundEntry& e = *need[mt.entry];
            matched[mt.entry] = true;
            Mirror m;
            m.host_id = e.host_id, m.local_id = cand_id[mt.candidate], m.b = cand_b[mt.candidate];
            m.origin = Origin::adopted, m.state = MState::ground, m.entry = e, m.in_snapshot = true;
            std::memcpy(m.last_pos, candidates[mt.candidate].pos, sizeof(m.last_pos));
            m.still_since = now;
            const auto extra = g_extra.find(m.local_id);
            const bool move = mt.distance > 0.5 || (extra != g_extra.end() && extra->second.on_host);
            ShowExtra(m.local_id, m.b, "the host's floor has it");
            LOG("[floor] adopt host %llX -> local %llX: name %08X, %.2f m, mission %d%s%s",
                static_cast<unsigned long long>(e.host_id), static_cast<unsigned long long>(m.local_id), e.name,
                mt.distance, entries[mt.entry].mission ? 1 : 0, mt.copied ? ", the same piece of the copied world" : "", move ? ", moved to the host's spot" : "");
            if (move) {
                const WorldTransform t = TransformOf(e.place);
                CallSetTransform(m.b, &t);
                std::memcpy(m.last_pos, e.place.pos, sizeof(m.last_pos));
            }
            g_by_local[m.local_id] = m.host_id;
            g_mirrors[m.host_id] = m;
        }
        for (std::size_t i = 0; i < need.size(); ++i) {
            if (matched[i]) continue;
            // Your own drop, picked up again before this snapshot showed the host's piece (test 2026-12-13 17:29: the
            // host's three pieces came 16 s after the claim; the guest had them on its back again, so no loose piece
            // matched, the copies made for them failed, and the host's stayed on its floor while the guest carried
            // the originals). Your piece is the mirror, held: the host must still give its piece (TAKE).
            bool own_held = false;
            std::unordered_map<std::uint64_t, OwnSent> own = g_own_sent;
            own.insert(g_own_picked.begin(), g_own_picked.end());
            for (const auto& [own_id, sent] : own) {
                if (g_by_local.count(own_id) || net::GroundOnBed(need[i]->flags) || sent.name != need[i]->name || Dist(sent.pos, need[i]->place.pos) > 1.0)
                    continue;
                void* ob = ById(mgr, own_id);
                Rec orr;
                if (!ob || !ReadRec(ob, &orr) || !orr.At<void*>(kSlot)) continue;
                Mirror m;
                m.host_id = need[i]->host_id, m.local_id = own_id, m.b = ob;
                m.carry.link = Rd<std::uint64_t>(ob, kMission);
                m.origin = Origin::adopted, m.state = MState::held, m.entry = *need[i], m.in_snapshot = true;
                std::memcpy(m.last_pos, sent.pos, sizeof(m.last_pos));
                m.still_since = now;
                g_by_local[own_id] = m.host_id;
                Mirror& placed = g_mirrors[m.host_id] = m;
                LOG("[floor] adopt host %llX -> local %llX: your own drop, already picked up again: taking the host's "
                    "piece", static_cast<unsigned long long>(m.host_id), static_cast<unsigned long long>(own_id));
                OpenTake(placed, now);
                own_held = true;
                break;
            }
            if (own_held) continue;
            // The host's order or lost cargo is shown too (owner, 2026-12-12): a plain copy (no order here: the
            // guest can carry it, only the host can deliver it). This world's own order pieces are still never used
            // for it (2026-12-11 20:34: the guest's own order failed).
            if ((need[i]->flags & net::kGroundMission) && g_mission_not_made.size() < 4096 &&
                g_mission_not_made.insert(need[i]->host_id).second)
                LOG("[floor] host %llX (name %08X) is the host's order cargo: shown here as a plain copy (at its "
                    "terminal the host's game hands it in)", static_cast<unsigned long long>(need[i]->host_id), need[i]->name);
            Mirror m;
            m.host_id = need[i]->host_id, m.entry = *need[i], m.in_snapshot = true;
            m.origin = Origin::created, m.state = MState::creating;
            g_mirrors[m.host_id] = m;  // made after the unlock (Request takes the lock itself)
        }
    }
    for (auto& [id, m] : g_mirrors) {
        const bool reserved = m.in_snapshot && (m.entry.flags & net::kGroundHeldByGuest);
        if (reserved) m.asked = false;
        if (!AskAgain(m.state == MState::held, m.stored, m.carry.waiting || !m.b, reserved, g_book.LastOpen(id, nullptr), m.asked)) continue;
        m.asked = true;
        LOG("[floor] the host does not hold %llX for you, you carry it: asked again", static_cast<unsigned long long>(id));
        OpenTake(m, now);
    }
    // Mirrors whose piece left the host's floor (the host took, delivered or lost it): put away, kept (spec (7)).
    // Only well inside the snapshot's radius: beyond it the host does not report, so absence means nothing.
    for (auto it = g_mirrors.begin(); it != g_mirrors.end();) {
        Mirror& m = it->second;
        if (!MayPutAway(m.in_snapshot, g_book.HasOpen(m.host_id, net::ClaimOp::drop))) {
            ++it;
            continue;
        }
        if (m.state == MState::creating && !m.local_id) {  // not asked for yet: not needed any more
            it = g_mirrors.erase(it);
            continue;
        }
        const double center[3] = {g.center[0], g.center[1], g.center[2]};
        if (m.state == MState::ground && m.b && !Rd<void*>(m.b, kSlot) && m.in_slot.streak == 0 &&
            Dist(m.last_pos, center) <= g.radius - kStashMargin) {
            if (m.bed_aside) {
                selfcheck::Auto("truck-unload", m.off_fell < 0.5, "%llX, which the host took off its truck, moved %.2f m at most before it was put away; shown again by the game %d time(s)",
                                static_cast<unsigned long long>(m.host_id), m.off_fell, m.off_shown);
                selfcheck::Ask("truck-unload", "%s took cargo off the truck: did it go without falling to the ground on your screen?", session::DisplayName(0).c_str());
            }
            if (Rd<std::uint64_t>(m.b, kMission) != 0 &&
                (Rd<std::uint32_t>(m.b, kFlags) & kConsumedOnDetach) != kConsumedOnDetach) {
                // This world's own order cargo is never put away or deleted (2026-12-14 14:00:13, game over: the
                // guest dropped its story order piece, it was adopted as the host's plain copy, the host picked the
                // copy up, the guest's piece was stashed and gone, and its order failed back to a checkpoint). It
                // stays where it is, unlinked: the order belongs to this world.
                // The same order's parcel, taken by the host: out of sight and reach until it lies there again or the session ends.
                const auto own = Rd<std::uint64_t>(m.b, kMission);
                const bool same = m.entry.link && (m.entry.link == own || (posts::OwnLostParcel(own) && posts::OwnLostParcel(m.entry.link)));
                const bool aside = same && HideRecord(m.b, true);
                if (aside)
                    g_extra[m.local_id] = Extra{{m.last_pos[0], m.last_pos[1], m.last_pos[2]}, m.entry.name, now, true};
                LOG("[floor] host %llX (local %llX) left the host's floor: yours is order cargo here, kept and unlinked%s",
                    static_cast<unsigned long long>(m.host_id), static_cast<unsigned long long>(m.local_id),
                    aside ? ", out of sight: the host has the order's parcel" : "");
                g_by_local.erase(m.local_id);
                it = g_mirrors.erase(it);
                continue;
            }
            if ((Rd<std::uint32_t>(m.b, kFlags) & kConsumedOnDetach) == kConsumedOnDetach) {
                // Lost cargo: never stashed (the Detach back out would consume it). The host has it now: yours goes;
                // a new mirror is made if the host puts it down again.
                g_to_delete.push_back(m.local_id);
                LOG("[floor] lost cargo %llX (local %llX): the host's piece left its floor, yours is deleted",
                    static_cast<unsigned long long>(m.host_id), static_cast<unsigned long long>(m.local_id));
                g_by_local.erase(m.local_id);
                it = g_mirrors.erase(it);
                continue;
            }
            if (!g_stash_slot) {
                static bool s_logged = false;
                if (!s_logged) s_logged = true, LOG("[floor] no stash slot in this world: mirrors are not put away");
            } else {
                Rec r;
                ReadRec(m.b, &r);
                const WorldTransform saved = TransformOf(r);
                if (Stash(m.local_id, m.b, "the host's piece left the floor")) {
                    m.stash_saved = saved;
                    LOG("[floor] away %llX (local %llX): the host's piece left its floor, yours is put away",
                        static_cast<unsigned long long>(m.host_id), static_cast<unsigned long long>(m.local_id));
                    SetState(m, MState::away, "the host's piece left the floor");
                }
            }
        }
        ++it;
    }
}

// The guest's own drops (NEW_DROP): a record that left the player's carriers and now lies loose and still, not a
// mirror of a host piece and not mission cargo, is sent to the host, which makes the same piece on its floor; the
// guest then adopts its own piece as that piece's mirror when it shows in the snapshot. Context L.
void GuestOwnDrops(void* mgr, ULONGLONG now) {
    if (g_first_poll_after_load || g_elsewhere) {  // a load: what was carried before means nothing now; another continent: not the host's floor
        g_own_drops.clear();
        g_carried_prev = g_carried_now;
        return;
    }
    for (std::uint64_t id : g_carried_prev) {
        if (std::find(g_carried_now.begin(), g_carried_now.end(), id) != g_carried_now.end() || g_by_local.count(id) ||
            g_own_sent.count(id))
            continue;
        bool watched = false;
        for (const OwnDrop& d : g_own_drops) watched |= d.id == id;
        if (!watched && g_own_drops.size() < 32) g_own_drops.push_back({id, now, 0, {}});
    }
    g_carried_prev = g_carried_now;
    for (auto it = g_own_drops.begin(); it != g_own_drops.end();) {
        OwnDrop& d = *it;
        void* b = ById(mgr, d.id);
        Rec r;
        std::uint32_t name = 0;
        if (!b || !ReadRec(b, &r) || g_by_local.count(d.id) || r.At<void*>(kSlot) || now - d.since > kOwnDropWaitMs) {
            it = g_own_drops.erase(it);  // gone (delivered, used), in a slot again, a mirror after all, or never settled
            continue;
        }
        if (!Shareable(mgr, b, r, &name)) {  // not loose yet (being thrown, or a kind that is never shared)
            ++it;
            continue;
        }
        // Order cargo is shared too (owner, 2026-12-12): the host gets a plain copy (it cannot deliver it); the first
        // player to take the piece has it, so if the host takes it, your order piece is put away. (Logged with the
        // claim: here it was logged every frame while the piece settled, 162 lines in the 17:29 test.)
        const WorldTransform t = TransformOf(r);
        if (!d.still_since || Dist(t.pos, d.pos) > 0.05) {
            for (int i = 0; i < 3; ++i) d.pos[i] = t.pos[i];
            d.still_since = now;
            ++it;
            continue;
        }
        if (now - d.still_since < kOwnDropStillMs) {
            ++it;
            continue;
        }
        net::FloorClaim c;
        c.op = net::ClaimOp::new_drop;
        // Lost cargo made since you came (an animal you caught) has a number the host's save may have given to another piece: not told.
        const auto link = r.At<std::uint64_t>(kMission);
        c.host_id = posts::OwnLostParcel(link) && visit::Here() && !g_copied.count(d.id) ? 0 : link;
        c.guest_key = static_cast<std::uint32_t>(d.id);
        c.name = name;
        c.place = PlaceOf(r);
        const std::uint32_t req = g_book.Open(c, now);
        g_own_sent[d.id] = {{c.place.pos[0], c.place.pos[1], c.place.pos[2]}, name};
        LOG("[floor] new drop req %u sent: your piece %llX (name %08X) at %.2f %.2f %.2f goes on the host's floor%s", req,
            static_cast<unsigned long long>(d.id), name, c.place.pos[0], c.place.pos[1], c.place.pos[2],
            r.At<std::uint64_t>(kMission) ? " (order cargo: the others get a plain copy)" : "");
        ProbeSavedFields(b, "your new drop");
        it = g_own_drops.erase(it);
    }
}

// One floor for everyone (the owner, 2026-12-26: lost and other cargo only the guest saw, taken twice): what lies in this world and not
// on the host's floor is put aside while the host is within 500 m. Farther away the host's game may not have loaded that ground,
// so yours stays; what you pick up there is kept in mind, and the host's twin is taken when its list shows it. Never your own order's
// cargo, nor anything you or a vehicle carried. Nothing is deleted: all of it is shown again when the session ends. Context L.
// A story parcel put aside because the host carries it: your order's marker follows the record, so it stayed on the shelf where the
// parcel had lain (the owner, 2026-12-27 01:50). It goes with the host, still hidden, as the host's own does with a guest.
// The marker itself is left out meanwhile (game::SetUnmarked): on the host it never went away (the owner, 2026-12-27).
void ExtrasFollowHost(void* mgr) {
    if (!g_have_partner || g_elsewhere) return;
    for (auto& [id, x] : g_extra) {
        void* b = x.aside ? ById(mgr, id) : nullptr;
        if (!b || Rd<void*>(b, kSlot) || !orderpicks::HostHas(Rd<std::uint64_t>(b, kMission))) continue;
        if (orders::IsShared(Rd<std::uint64_t>(b, kMission) & kLinkMask)) continue;  // sharedcargo's: beside the host it came near a terminal, and yours was handed in
        WorldTransform at{};
        if (!game::ReadMemory(static_cast<char*>(b) + kTransform, &at, sizeof(at))) continue;
        WorldTransform t = at;
        t.pos[0] = g_partner.pos[0], t.pos[1] = g_partner.pos[1], t.pos[2] = g_partner.pos[2] + kOnBackHeight;
        if (Dist(at.pos, t.pos) <= 0.3) continue;
        if (!x.on_host) {
            x.on_host = true, x.home = at;
            LOG("[floor] your world's %llX (name %08X) now follows the host who carries the order's parcel",
                static_cast<unsigned long long>(id), x.name);
        }
        CallSetTransform(b, &t);
    }
}

// What the host took off its truck (into its hands, or used up) is out of the slot here at once, but put away only with the next list, a second
// later: until then it fell to the ground, the game showed it again and it took damage (the owner, 2026-12-29). Context L.
void HoldOffBed(void* mgr) {
    for (auto& [hid, m] : g_mirrors) {
        if (!m.bed_aside || m.state != MState::ground || m.in_snapshot) continue;
        void* const b = ById(mgr, m.local_id);
        WorldTransform at{};
        if (!b || b != m.b || Rd<void*>(b, kSlot) || !game::ReadMemory(static_cast<char*>(b) + kTransform, &at, sizeof(at))) continue;
        const double off = Dist(at.pos, m.off_at.pos);
        m.off_fell = std::max(m.off_fell, off);
        if (off > 0.05) CallSetTransform(b, &m.off_at);
        if (!RecordHidden(b)) ++m.off_shown, HideRecord(b, true);
    }
}

void GuestExtras(void* mgr, ULONGLONG now) {
    HoldOffBed(mgr);
    ExtrasFollowHost(mgr);
    if (now - g_extras_ms < 1000) return;
    g_extras_ms = now;
    if (g_elsewhere) {  // nothing to share this map's floor with
        for (const auto& [id, x] : g_extra)
            if (void* b = x.aside ? ById(mgr, id) : nullptr; b && !Rd<void*>(b, kSlot)) ShowAside(b, x);
        g_extra.clear();
    }
    if (!g_have_partner || !g_snap.seq) return;
    const double host_m = Dist(g_partner.pos, g_me);
    const double center[3] = {g_snap.center[0], g_snap.center[1], g_snap.center[2]};
    constexpr std::size_t kAllRecords = 0x80;
    for (const std::size_t offset : {kLiveCount, kAllRecords}) {
        const auto n = Rd<std::int32_t>(mgr, offset);
        void* const* list = Rd<void* const*>(mgr, offset + 8);
        for (std::int32_t i = 0; list && i < n && i < 0x8000; ++i) {
            void* b = Rd<void*>(list, std::size_t(i) * 8);
            const auto id = Rd<std::uint64_t>(b, kId);
            if (!b || Rd<void*>(b, kSlot)) {
                if (!b || g_on_mule.count(id)) continue;
                const auto it = g_extra.find(id);
                if (it != g_extra.end()) {
                    if (std::find(g_carried_now.begin(), g_carried_now.end(), id) != g_carried_now.end()) {
                        g_own_picked[id] = {{it->second.pos[0], it->second.pos[1], it->second.pos[2]}, it->second.name};
                        LOG("[floor] you picked up %llX (name %08X) of your own world, the host %.0f m away: its twin is taken when the "
                            "host's list shows it", static_cast<unsigned long long>(id), it->second.name, host_m);
                    }
                    g_extra.erase(it);
                }
                if (g_was_in_slot.size() < 16384) g_was_in_slot.insert(id);
                continue;
            }
            if (g_by_local.count(id)) continue;
            Rec r;
            std::uint32_t name = 0;
            if (g_was_in_slot.count(id) || g_own_sent.count(id) || g_abandoned.count(id) || storage::WasCarried(b) || !ReadRec(b, &r) ||
                !Shareable(mgr, b, r, &name))
                continue;
            const auto order = r.At<std::uint64_t>(kMission);
            const bool lost = (r.At<std::uint32_t>(kFlags) & kConsumedOnDetach) == kConsumedOnDetach || posts::OwnLostParcel(order);
            // Your own order's stays, but for a story order's parcel the host has picked up: one for both (the owner, 2026-12-27).
            const bool host_has = order && !lost && !posts::PerSaveOrder(order) && orderpicks::HostHas(order);
            if (!host_has && !MayPutAside(order != 0, lost, visit::Here() && g_copied.count(id))) {
                // Its floor tells it before its picks do: not shown for that moment.
                if (const auto it = g_extra.find(id); it != g_extra.end() && it->second.aside && now - it->second.since >= kExtraWaitMs) ShowExtra(id, b, "the host no longer has the order's parcel");
                continue;
            }
            const WorldTransform t = TransformOf(r);
            const auto [it, first] = g_extra.try_emplace(id, Extra{{t.pos[0], t.pos[1], t.pos[2]}, name, now});
            Extra& x = it->second;
            if (first || now - x.since < kExtraWaitMs) continue;
            const double piece_host_m = Dist(g_partner.pos, t.pos);
            const bool aside = host_has || KeepAside(x.aside, piece_host_m, Dist(center, t.pos), g_snap.radius);
            if (!aside) {
                if (x.aside) ShowExtra(id, b, "the host is far away");
                continue;
            }
            if (x.aside && RecordHidden(b)) continue;
            const bool ok = HideRecord(b, true) && RecordHidden(b);
            static int s_logged = 0;
            if (!x.aside && s_logged < 300)
                ++s_logged, LOG("[floor] your world's %llX (name %08X%s) at %.1f %.1f is not on the host's floor, the host %.0f m from it: %s",
                                static_cast<unsigned long long>(id), name, host_has ? ", the order parcel the host carries" : lost ? ", lost cargo" : "", t.pos[0], t.pos[1], piece_host_m,
                                ok ? "put aside, out of sight and reach" : "could NOT be put aside, tried again");
            x.aside = x.aside || ok;
        }
    }
}

// This world's MULEs' cargo that has no place beside the host's (MadeFor, floor_logic.hpp): deleted. Only pieces seen on a MULE,
// in no order, that you never carried. Context L.
std::unordered_map<std::uint64_t, MadeFor> g_made_for;  // host id -> the copy made for it
ULONGLONG g_mule_drops_ms = 0;
void GuestMuleDrops(void* mgr, ULONGLONG now) {
    if (now - g_mule_drops_ms < 500) return;
    g_mule_drops_ms = now;
    constexpr std::size_t kAllRecords = 0x80, kSlotNode = 0x8, kNodeCarrier = 0x10;
    constexpr std::uint8_t kBandit = 2, kAnotherAreaBandit = 26;  // EDSBaggageCarrierType (table at 0x2DFDBC0)
    for (const std::size_t offset : {kLiveCount, kAllRecords}) {
        const auto n = Rd<std::int32_t>(mgr, offset);
        void* const* list = Rd<void* const*>(mgr, offset + 8);
        for (std::int32_t i = 0; list && i < n && i < 0x8000; ++i) {
            void* b = Rd<void*>(list, std::size_t(i) * 8);
            const auto id = Rd<std::uint64_t>(b, kId);
            if (void* slot = Rd<void*>(b, kSlot)) {
                const auto carrier = Rd<std::uint8_t>(Rd<void*>(slot, kSlotNode), kNodeCarrier);
                if ((carrier == kBandit || carrier == kAnotherAreaBandit) && g_on_mule.size() < 4096) g_on_mule.insert(id);
                continue;
            }
            if (!g_on_mule.count(id) || g_by_local.count(id) || storage::WasCarried(b)) continue;
            Rec r;
            std::uint32_t name = 0;
            if (!ReadRec(b, &r) || r.At<std::uint64_t>(kMission) || !Shareable(mgr, b, r, &name)) continue;
            const WorldTransform t = TransformOf(r);
            MadeFor* twin = TwinOf(g_made_for, name, t.pos, now);
            if (!twin) continue;
            twin->used = true;
            g_on_mule.erase(id);
            g_to_delete.push_back(id);
            LOG("[floor] your MULE's piece %llX (name %08X) at %.1f %.1f: the host's is here already, yours goes",
                static_cast<unsigned long long>(id), name, t.pos[0], t.pos[1]);
        }
    }
}

void GuestLocked(void* mgr, ULONGLONG now) {
    CacheStash(mgr);
    WatchFirstCargo(mgr, now);
    RunFollowups(mgr, now);
    // 1b. The host's pieces you handed in (test 2026-12-13 18:33: the guest's own world reloaded on the way, so the
    // records' disappearance was taken for the load and the host never heard): GONE with the terminal, so the host's
    // game hands its own piece in there too.
    {
        std::vector<std::pair<std::uint64_t, std::uint32_t>> handed;
        {
            std::lock_guard<std::mutex> l(g_handed_mu);
            handed.swap(g_handed_in);
        }
        for (const auto& [id, terminal] : handed) {
            const auto bl = g_by_local.find(id);
            if (bl == g_by_local.end()) continue;
            const auto mit = g_mirrors.find(bl->second);
            if (mit == g_mirrors.end()) continue;
            Mirror& m = mit->second;
            if (m.state == MState::bed) OpenTake(m, now);  // off the truck: yours first, or the host refuses it
            OpenClaimFor(m, net::ClaimOp::gone, now, terminal);
            SetState(m, MState::gone, "you handed it in: the host's game hands its piece in at the same terminal");
            g_by_local.erase(bl);
            g_mirrors.erase(mit);
        }
    }
    // 1c. You opened a terminal with host pieces your own game cannot hand in: the host's game is asked to.
    std::uint32_t terminal = 0;
    std::vector<std::uint64_t> offered;
    {
        std::lock_guard<std::mutex> l(g_handed_mu);
        std::swap(terminal, g_opened_terminal);
        offered.swap(g_offered);
    }
    if (terminal) {
        int asked = 0;
        for (auto& [hid, m] : g_mirrors) {
            if (m.state == MState::held && !m.stored && asked < 8 && AskHostToDeliver(m.entry.link, m.local_id, offered) &&
                OpenClaimFor(m, net::ClaimOp::deliver, now, terminal))
                ++asked;
        }
        // The host's order cargo that lies on a truck beside you: one ask for each truck, the host's game takes what is on it.
        std::vector<const void*> trucks;
        if constexpr (kDevTools)
            for (auto& [hid, m] : g_mirrors) {
                const auto* bed = m.state == MState::bed && m.in_snapshot && net::GroundOnBed(m.entry.flags) ? BedOf(m.bed) : nullptr;
                if (!bed || asked >= 8 || Dist(bed->pos, g_me) > kTerminalBedM || std::find(trucks.begin(), trucks.end(), bed->node) != trucks.end() ||
                    !AskHostToDeliver(m.entry.link, m.local_id, offered) || !OpenClaimFor(m, net::ClaimOp::deliver, now, terminal, bed->pos)) continue;
                trucks.push_back(bed->node), ++asked;
            }
    }
    // Hand-ins above have explicit evidence. Never infer them from the
    // temporary disappearance of a carried copy during a world transition.
    const bool scene = game::ReadGameState().cutscene;
    // 2. Each mirror still the record it was; 3. pick-ups seen over 2 polls.
    std::vector<std::uint64_t> lost, landed;
    for (auto& [hid, m] : g_mirrors) {
        if (m.state == MState::creating) {
            Verify(mgr, m, now);
            continue;
        }
        if (m.state == MState::gone || (!m.b && !m.carry.waiting)) continue;
        void* b = ById(mgr, m.local_id);  // verifies the full local ID
        if (m.state == MState::held) {
            const bool waiting = m.carry.waiting;
            const auto action = m.carry.Check(scene, g_first_poll_after_load, m.stored,
                b && !(Rd<std::uint32_t>(b, kFlags) & 8), m.entry.name,
                Rd<std::uint32_t>(Rd<void*>(b, kItem), kItemName), Rd<std::uint64_t>(b, kMission));
            if (action == GuestCarryAction::wait) {
                if (!waiting) LOG("[floor] mirror %llX: waiting for carried local %llX",
                    static_cast<unsigned long long>(hid), static_cast<unsigned long long>(m.local_id));
                m.b = nullptr;
                continue;
            }
            if (action == GuestCarryAction::unrelated) {
                LOG("[floor] mirror %llX: local identity changed, leaving it alone; the host's piece goes back on its floor",
                    static_cast<unsigned long long>(hid));
                m.b = nullptr;  // not the host's piece: nothing of it is sent
                OpenClaimFor(m, net::ClaimOp::drop, now);
                lost.push_back(hid);
                continue;
            }
            if (waiting) LOG("[floor] mirror %llX: carried local %llX returned",
                static_cast<unsigned long long>(hid), static_cast<unsigned long long>(m.local_id));
            if (scene && !Rd<void*>(b, kSlot)) {
                m.b = b;
                continue;  // temporarily detached in a scene is not a DROP
            }
        }
        if (!b || (Rd<std::uint32_t>(b, kFlags) & 8)) {
            // Delivered, consumed, deleted, or wiped by a load of this world. Forgotten (not kept as gone): the next
            // snapshot adopts or makes it again if the host's piece is still on the floor. A piece this guest held
            // (taken, granted) is told to the host (GONE, issue #3), unless a load wiped it.
            if (m.state == MState::held && !m.stored && !g_first_poll_after_load) {
                OpenClaimFor(m, net::ClaimOp::gone, now);
                SetState(m, MState::gone, "you used it up (delivered, consumed or lost): the host's piece goes too");
            } else {
                SetState(m, MState::gone, "the record is no longer there: forgotten");
            }
            lost.push_back(hid);
            continue;
        }
        m.b = b;
        void* slot = Rd<void*>(b, kSlot);
        WorldTransform t{};
        game::ReadMemory(static_cast<char*>(b) + kTransform, &t, sizeof(t));
        if (Dist(t.pos, m.last_pos) > 0.05) {
            std::memcpy(m.last_pos, t.pos, sizeof(m.last_pos));
            m.still_since = now;
        }
        if (m.state == MState::bed) {
            const bool gone = !OnBed(slot);
            const vehicleprobe::Bed* const was = BedOf(m.bed);
            if (!gone) m.bed = Rd<void*>(slot, 8);
            const vehicleprobe::Bed* bed = BedOf(m.bed);
            if (kDevTools && !gone && was && bed && was->node != bed->node) {  // to the host as any piece you take and load
                SetState(m, MState::held, "you moved it to another vehicle");
                m.load_retry = now + 1000;
                OpenTake(m, now);
                continue;
            }
            if (bed) std::memcpy(m.last_pos, bed->pos, sizeof(m.last_pos));
            if (!m.in_slot.Update(!gone) || !gone) continue;
            if (!slot && !YouUnloaded(bed != nullptr, bed && bed->theirs)) {
                SetState(m, MState::ground, "off the truck without you: it goes on again");
                continue;
            }
            SetState(m, MState::held, "you took it off the truck");
            OpenTake(m, now);
            if (!slot) {
                SetState(m, MState::ground, "you put it down beside the truck");
                OpenClaimFor(m, net::ClaimOp::drop, now);
                m.settle.Arm(now);
            }
            continue;
        }
        if (m.state == MState::away && CarrierOf(slot) != 9) {
            if (slot != g_stash_slot) {
                LOG("[floor] mirror %llX left the stash by itself (slot %p)", static_cast<unsigned long long>(hid), slot);
                SetState(m, slot ? MState::held : MState::ground, "not in the stash any more");
            }
            continue;
        }
        const auto carrier = CarrierOf(slot);
        if (carrier == 9 && slot != g_stash_slot) {
            // Confiscation is reversible. Keep the same mirror and order link,
            // never consume the original or report the guest as wearing it.
            if (!m.stored || !m.in_snapshot || !(m.entry.flags & net::kGroundStored)) {
                m.stored = true;  // exclude from post adoption even while the claim queue is full
                if (now < m.store_retry || g_book.Size() >= ClaimBook::kOpenMax ||
                    g_book.HasOpen(hid, net::ClaimOp::store)) continue;
                m.store_retry = now + 2000;
                SetState(m, MState::held, "reserved in MULE storage");
                m.settle.Disarm();
                OpenClaimFor(m, net::ClaimOp::store, now);
            }
            continue;
        }
        if (m.stored) {
            if (!slot || slot == g_stash_slot) {
                // A loose return uses the normal debounced DROP path below.
                if (slot) continue;
            } else if (!(carrier == 7 || (carrier == 8 && Rd<std::uint8_t>(slot, 0) == 0x1C))) {
                if (!carrier || g_book.Size() >= ClaimBook::kOpenMax || g_book.HasOpen(hid, net::ClaimOp::store)) continue;
                OpenTake(m, now);
            }
            m.stored = false;
            m.store_retry = 0;
        }
        const bool box = carrier == 7 || (carrier == 8 && Rd<std::uint8_t>(slot, 0) == 0x1C);  // a station's shared locker too (posts.cpp)
        if (slot && slot != g_stash_slot && box && (m.state == MState::ground || m.state == MState::held)) {
            // Ordinary player postboxes use PUT. Preserve proof of this transfer
            // even if the one-second inventory sampler missed the pickup.
            posts::NoteDeposit(m.local_id);
            if (m.state == MState::ground) OpenTake(m, now);
            OpenClaimFor(m, net::ClaimOp::gone, now);
            SetState(m, MState::gone, "into a regular postbox");
            lost.push_back(hid);
            continue;
        }
        const bool in_carrier = slot && slot != g_stash_slot;
        const bool on_way = !slot && (m.state == MState::ground || m.state == MState::held);
        if (on_way && Caught(mgr, b)) m.caught_ms = now;
        const bool caught = on_way && m.caught_ms && now - m.caught_ms < kLandMs;
        if (m.caught && in_carrier) {
            if (m.give_up) {
                landed.push_back(hid);
                continue;
            }
            if (!g_book.HasOpen(hid, net::ClaimOp::take))
                selfcheck::Auto("hook-one-owner", m.in_snapshot && (m.entry.flags & net::kGroundHeldByGuest), "your sticky gun brought %llX in: the host %s",
                                static_cast<unsigned long long>(hid), m.in_snapshot && (m.entry.flags & net::kGroundHeldByGuest) ? "has it as yours" : "does not have it as yours"),
                    m.caught = false, m.caught_ms = 0;
        } else if (caught != m.caught) {
            LOG("[floor] your sticky gun %s %llX", caught ? "has" : "let go", static_cast<unsigned long long>(hid));
            m.caught = caught;
            if (!caught) m.give_up = false;
        }
        // You put the host's piece on a truck: the host puts its own on its truck. Refused (it has none there): it stays yours, asked again.
        if (m.state == MState::held && OnBed(slot) && now >= m.load_retry && !(m.in_snapshot && net::GroundOnBed(m.entry.flags)))
            if (const auto* bed = BedOf(Rd<void*>(slot, 8)); bed && CopiedCargo(Rd<const void*>(b, kItem))) {
                m.load_retry = now + 10000;
                OpenClaimFor(m, net::ClaimOp::load, now, bed->bike, bed->pos);
            }
        // What your sticky gun pulls in is taken at the catch, not when it lands: nobody else gets it on its way.
        const bool carried = in_carrier || caught;
        // The host's order may start here only after you picked its piece up (2026-12-23, the gauges).
        if (carried && m.state == MState::held) LinkHeld(m, true);
        if (!carried && m.state == MState::ground && !m.bed_aside && !(m.in_snapshot && net::GroundOnBed(m.entry.flags))) WearStep(m, b, now);
        else m.wear_known = false;  // carried or away: agreed again when it lies on the floor
        // A piece this guest dropped, lying still for 1 s: its resting place to the host (SETTLE), once.
        if (!carried && m.state == MState::ground && m.in_slot.streak == 0 && m.settle.Due(m.still_since, now))
            OpenClaimFor(m, net::ClaimOp::settle, now);
        if (!m.in_slot.Update(carried)) continue;
        if (carried && m.state == MState::ground) {
            SetState(m, MState::held, "you picked it up");
            m.in_slot.state = true;
            m.settle.Disarm();
            OpenTake(m, now);
        } else if (!carried && m.state == MState::held) {
            // The host puts its record back on its floor here (DROP); the take may still be open: the host handles
            // the claims in order, so take then drop leaves it on the floor either way.
            SetState(m, MState::ground, "you put it down: the host's piece goes back on its floor here");
            OpenClaimFor(m, net::ClaimOp::drop, now);
            m.settle.Arm(now);
        }
    }
    for (std::uint64_t hid : landed) {  // the host had refused it: another player has it
        const bool out = GiveUpRefused(mgr, hid);
        selfcheck::Auto("hook-one-owner", out, "your sticky gun brought %llX in, which another player has: yours %s", static_cast<unsigned long long>(hid), out ? "goes" : "stays, there are two");
        if (!out) g_mirrors[hid].give_up = g_mirrors[hid].caught = false, g_mirrors[hid].caught_ms = 0;
    }
    for (std::uint64_t hid : lost) {
        g_by_local.erase(g_mirrors[hid].local_id);
        g_mirrors.erase(hid);
    }
    for (auto it = g_abandoned.begin(); it != g_abandoned.end();) {  // a late create: adopted, or deleted after the unlock
        const std::uint64_t late = it->first;
        void* b = ById(mgr, late);
        if (b && !Rd<void*>(b, kSlot)) {
            const auto mit = g_mirrors.find(it->second);
            Mirror* m = mit == g_mirrors.end() ? nullptr : &mit->second;
            const bool wanted = m && m->in_snapshot && !m->b &&
                                (m->state == MState::gone || (m->state == MState::creating && !m->local_id));
            if (wanted) {
                m->local_id = late, m->create_ms = now;
                m->state = MState::creating;
                g_by_local[late] = m->host_id;
                LOG("[floor] create %llX showed up late: it is host %llX's mirror after all",
                    static_cast<unsigned long long>(late), static_cast<unsigned long long>(m->host_id));
                Verify(mgr, *m, now);
            } else {
                LOG("[floor] create %llX showed up late: a stray, deleted", static_cast<unsigned long long>(late));
                g_to_delete.push_back(late);
            }
            it = g_abandoned.erase(it);
        } else {
            ++it;
        }
    }
    GuestOwnDrops(mgr, now);
    g_first_poll_after_load = false;
    // 5. The newest snapshot.
    if (g_snap_new) {
        g_snap_new = false;
        if (!g_elsewhere) ApplySnapshot(mgr, now);
    }
    GuestMuleDrops(mgr, now);
    GuestExtras(mgr, now);
}

// Guest step 7: up to 4 mirrors made per frame, without the lock (Request takes it itself).
void GuestCreates(void* mgr, ULONGLONG now) {
    int made = 0;
    for (auto& [hid, m] : g_mirrors) {
        if (made >= 4) break;
        if (m.state != MState::creating || m.local_id || now < m.retry_ms) continue;
        if (net::GroundOnBed(m.entry.flags) && !BedNear(m.entry.place.pos, true, m.entry.flags & net::kGroundBike)) continue;  // that truck does not stand here (yet)
        if (!CallItemByName(m.entry.name)) {  // an unknown name is never requested (the processor would drop it)
            LOG("[floor] create for host %llX: name %08X is unknown in this game: not made",
                static_cast<unsigned long long>(hid), m.entry.name);
            SetState(m, MState::gone, "unknown name");
            continue;
        }
        alignas(16) std::uint8_t req[0xF0] = {};
        CallRequestInit(req);
        // The request (spec "game_calls"): +0 mission 0 (a mirror is plain cargo), +0x10 name, +0x18 position,
        // +0x30 rotation, +0xB4 / +0xBC / +0xC4 case, contents, amount as absolute values (>= 0).
        std::memcpy(req + 0x10, &m.entry.name, 4);
        std::memcpy(req + 0x18, m.entry.place.pos, 24);
        if (net::GroundOnBed(m.entry.flags)) {  // above the truck, not inside it: it goes on it once it is there (GuestBeds)
            const double z = m.entry.place.pos[2] + 2.5;
            std::memcpy(req + 0x28, &z, 8);
        }
        std::memcpy(req + 0x30, m.entry.place.rot, 36);
        // Below 0 the request takes the item's default (spec "game_calls"): passed through as the host's values.
        const float lives[3] = {m.entry.place.case_life, m.entry.place.contents_life, m.entry.place.amount};
        std::memcpy(req + 0xB4, &lives[0], 4);
        std::memcpy(req + 0xBC, &lives[1], 4);
        std::memcpy(req + 0xC4, &lives[2], 4);
        std::uint64_t out = ~0ull;
        CallRequest(mgr, &out, req);
        ++made;
        if (out == ~0ull) {  // busy, an area load, or no free index (spec (1)): again in 0.5 s
            m.retry_ms = now + 500;
            if (now - g_refused_log_ms >= 2000) {
                g_refused_log_ms = now;
                LOG("[floor] create for host %llX refused by the game (busy, area load or no free index): again in "
                    "0.5 s", static_cast<unsigned long long>(hid));
            }
            continue;
        }
        m.local_id = out, m.create_ms = now, ++m.create_tries;
        g_by_local[out] = hid;
        MadeFor& mf = g_made_for[hid];  // made again later (picked up, put down): still one piece
        mf.name = m.entry.name, mf.ms = now;
        std::memcpy(mf.pos, m.entry.place.pos, sizeof(mf.pos));
        LOG("[floor] created %llX for host %llX: name %08X at %.2f %.2f %.2f (try %d)", static_cast<unsigned long long>(out),
            static_cast<unsigned long long>(hid), m.entry.name, m.entry.place.pos[0], m.entry.place.pos[1],
            m.entry.place.pos[2], m.create_tries);
    }
}

void KeepAt(Mirror& m, void* b) {
    game::ReadMemory(static_cast<char*>(b) + kTransform, &m.off_at, sizeof(m.off_at));
    m.off_fell = 0, m.off_shown = 0;
}

// Your copies follow the host's on and off its truck (NextBedStep). Without the manager lock, as every move in or out of a slot.
void GuestBeds(ULONGLONG now) {
    const double center[3] = {g_snap.center[0], g_snap.center[1], g_snap.center[2]};
    for (auto& [hid, m] : g_mirrors) {
        if ((m.state != MState::bed && m.state != MState::ground) || !m.b || now < m.bed_retry || m.in_slot.streak) continue;
        void* b = ById(g_mgr, m.local_id);
        void* const slot = b ? Rd<void*>(b, kSlot) : nullptr;
        if (!b || b != m.b || (m.state == MState::bed ? !OnBed(slot) : slot != nullptr) || g_book.LastOpen(hid, nullptr)) continue;
        const vehicleprobe::Bed* bed = slot ? BedOf(Rd<void*>(slot, 8)) : BedNear(m.entry.place.pos, true, m.entry.flags & net::kGroundBike);
        const bool in_range = bed && g_have_partner && Dist(bed->pos, center) <= g_snap.radius - kListMarginM && Dist(bed->pos, g_partner.pos) <= kGuestRadius;
        const BedStep step = NextBedStep(m.state == MState::bed, m.bed_aside, m.in_snapshot, m.entry.flags, in_range);
        std::string what;
        // The host moved it from its truck to its bike, or back: off this one first, then on that one as any other.
        if (step == BedStep::none && m.state == MState::bed && m.in_snapshot && net::GroundOnBed(m.entry.flags) && bed && bed->bike != !!(m.entry.flags & net::kGroundBike)) {
            m.bed_retry = now + 1000;
            MovePiece(b, PieceMove::away, nullptr, nullptr, &what);
            LOG("[floor] the host's %llX is on its %s now, not on this one: %s", static_cast<unsigned long long>(hid), bed->bike ? "truck" : "bike", what.c_str());
            if (!Rd<void*>(b, kSlot)) KeepAt(m, b), m.bed_aside = true, m.still_since = now, SetState(m, MState::ground, "the host moved it to another vehicle");
            continue;
        }
        if (step == BedStep::none || (step == BedStep::on && !bed)) continue;
        m.bed_retry = now + 1000;
        const WorldTransform t = TransformOf(m.entry.place);
        const bool ok = step == BedStep::on ? OntoBed(b, *bed, &what)
                                            : MovePiece(b, step == BedStep::down ? PieceMove::down : PieceMove::away, step == BedStep::down ? &t : nullptr, nullptr, &what);
        LOG("[floor] the host's %llX (local %llX) %s, truck %08X: %s", static_cast<unsigned long long>(hid), static_cast<unsigned long long>(m.local_id),
            step == BedStep::on ? "goes on the truck here too" : step == BedStep::down ? "lies on the host's floor" : "is on no truck and no floor of the host's: out of sight",
            bed ? BedId(bed->node) : 0u, what.c_str());
        if (step == BedStep::on ? ok : !Rd<void*>(b, kSlot)) {
            m.bed_aside = step == BedStep::off || (step == BedStep::down && !ok);
            if (step == BedStep::on) ShowOnBody(b), std::memcpy(m.last_pos, bed->pos, sizeof(m.last_pos));
            if (step == BedStep::down) std::memcpy(m.last_pos, t.pos, sizeof(m.last_pos));
            if (m.bed_aside) KeepAt(m, b);
            m.still_since = now;
            SetState(m, step == BedStep::on ? MState::bed : MState::ground, "as the host's");
        }
    }
}

void GuestClaims(ULONGLONG now) {
    for (const OpenClaim& c : g_book.Expire(now))
        LOG("[floor] %s req %u for %llX: no answer in 10 s, given up", OpName(c.claim.op), c.claim.req,
            static_cast<unsigned long long>(c.claim.host_id));
    session::PublishFloorClaims(g_book.List());
}

// Every 2 s: how far each loose mirror lies from the host's piece (spec "unresolved" 4), the 5 farthest named.
void GuestDriftLog(ULONGLONG now) {
    if (now - g_drift_log_ms < 2000) return;
    g_drift_log_ms = now;
    std::vector<std::pair<double, const Mirror*>> d;
    for (const auto& [id, m] : g_mirrors)
        if (m.state == MState::ground && m.in_snapshot && !(m.entry.flags & net::kGroundHeldByGuest))
            d.push_back({Dist(m.last_pos, m.entry.place.pos), &m});
    if (d.empty()) return;
    std::sort(d.begin(), d.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    double sum = 0;
    for (const auto& x : d) sum += x.first;
    LOG("[floor] %zu mirror(s) on the ground: from the host's spot mean %.2f m, max %.2f m", d.size(), sum / d.size(),
        d[0].first);
    for (std::size_t i = 0; i < d.size() && i < 5 && d[i].first > 0.05; ++i) {
        const Mirror& m = *d[i].second;
        LOG("[floor]   %llX: host %.2f %.2f %.2f, here %.2f %.2f %.2f (%.2f m)", static_cast<unsigned long long>(m.host_id),
            m.entry.place.pos[0], m.entry.place.pos[1], m.entry.place.pos[2], m.last_pos[0], m.last_pos[1],
            m.last_pos[2], d[i].first);
    }
}

// Disconnect (spec "Edge cases"): created mirrors on the ground or away are deleted (after the unlock), created ones
// in this player's carriers stay (they are its cargo now); adopted ones are left, and an adopted one put away goes
// back where it lay (it is this player's own piece).
// Visiting, the line dropped: this world may go on when it is back, and the host's pieces then lie on its floor (HostRestore). So what
// you carry of them leaves your hands here (GuestRefused), and what was out of sight stays so.
void GuestRestoreLocked(void* mgr, ULONGLONG) {
    CacheStash(mgr);
    const bool visiting = visit::Visiting();
    for (const auto& [id, host] : g_abandoned)  // late creates never seen
        if (void* b = ById(mgr, id); b && !Rd<void*>(b, kSlot)) g_to_delete.push_back(id);
    g_abandoned.clear();
    if (!visiting) {
        for (const auto& [id, x] : g_extra)
            if (void* b = x.aside ? ById(mgr, id) : nullptr; b && !Rd<void*>(b, kSlot)) ShowAside(b, x);
        g_extra.clear();
    }
    for (auto& [hid, m] : g_mirrors) {
        void* b = m.local_id ? ById(mgr, m.local_id) : nullptr;
        if (!b || m.carry.waiting) continue;
        void* slot = Rd<void*>(b, kSlot);
        const bool stashed = slot && slot == g_stash_slot;
        if (visiting && slot && !stashed) {
            LinkHeld(m, false);
            g_refused.push_back({m.local_id, m.entry.name, {m.last_pos[0], m.last_pos[1], m.last_pos[2]},
                                 m.origin == Origin::adopted && Rd<std::uint64_t>(b, kMission) != 0});
        } else if (m.origin == Origin::created) {
            if (!slot || stashed) g_to_delete.push_back(m.local_id);
            else LOG("[floor] disconnect: kept %llX (made for host %llX): in your carriers",
                     static_cast<unsigned long long>(m.local_id), static_cast<unsigned long long>(hid));
        } else if (stashed) {
            Unstash(m.local_id, b, m.stash_saved, "your own piece, back where it lay");
        }
    }
    g_mirrors.clear();  // done: Finish may still wait for GuestRefused
}
// Your own hand-in took what guests carry beside you too (handinprobe BuildDetour).
void HostOwnHandIn() {
    std::vector<std::pair<std::uint64_t, std::uint32_t>> handed;
    {
        std::lock_guard<std::mutex> l(g_handed_mu);
        handed.swap(g_handed_in);
    }
    std::vector<std::uint64_t> ids;
    for (const auto& [id, terminal] : handed) ids.push_back(id);
    HostDelivered(ids);
}
// Without the lock (MovePiece takes it): the delivered copies out of your carriers, then deleted with the others. Not
// while the terminal's menu is open: it may show them.
void GuestDelivered() {
    if (handinprobe::HandInBusy()) return;
    const auto gone = std::erase_if(g_delivered, [](std::uint64_t id) {
        void* b = ById(g_mgr, id);
        if (!b) return true;
        std::string what = "loose";
        if (Rd<void*>(b, kSlot) && !MovePiece(b, PieceMove::away, nullptr, nullptr, &what) &&
            what.rfind("the manager lock is busy", 0) == 0)
            return false;  // next frame
        LOG("[floor] delivered copy %llX: %s", static_cast<unsigned long long>(id), what.c_str());
        g_to_delete.push_back(id);
        return true;
    });
    if (gone) feed::Post("Delivered %s's cargo (%zu)", session::DisplayName(0).c_str(), gone);
}
// As GuestDelivered, for the pieces the host refused.
void GuestRefused(ULONGLONG now, const char* told = "Another player has that cargo already") {
    if (handinprobe::HandInBusy()) return;
    const auto gone = std::erase_if(g_refused, [&](const Refused& r) {
        void* b = ById(g_mgr, r.id);
        if (!b) return true;
        std::string what = "loose";
        const bool out = !Rd<void*>(b, kSlot) || MovePiece(b, PieceMove::away, nullptr, nullptr, &what);
        if (!out && what.rfind("the manager lock is busy", 0) == 0) return false;  // next frame
        std::erase(g_carried_prev, r.id);  // not a drop of yours
        LOG("[floor] refused piece %llX: %s, %s", static_cast<unsigned long long>(r.id), what.c_str(),
            !out ? "it stays" : r.order ? "out of sight, its order keeps it" : "deleted next");
        if (out && r.order) HideRecord(b, true), g_extra[r.id] = Extra{{r.pos[0], r.pos[1], r.pos[2]}, r.name, now, true};
        else if (out) g_to_delete.push_back(r.id);
        return true;
    });
    if (gone) feed::Post("%s", told);
}
// What the host's Sam carries is the host's; the copy of him in a guest's game must not have it too. EDSGameBaggageListItem_*
// (cargo-table.md): attribute +0x48, 0 Locked (every parcel; the backpack and blood bags are 1, Personal); contents +0x4C,
// 1 Weapon, 2 Equipment, 4 RawMaterial.
bool CopiedCargo(const void* item) {
    const auto contents = Rd<std::uint8_t>(item, 0x4C);
    return item && (contents == 4 || (contents != 1 && contents != 2 && Rd<std::uint8_t>(item, 0x48) == 0));
}
// After the unlock (Delete takes the lock itself). Each record is looked up again by its id right before: a worker
// thread may have delivered or deleted it since the locked pass.
void GuestDeletes(void* mgr, ULONGLONG) {
    for (std::uint64_t id : g_to_delete) {
        void* b = ById(mgr, id);
        void* slot = b ? Rd<void*>(b, kSlot) : nullptr;
        if (!b || (slot && slot != g_stash_slot)) {
            LOG("[floor] not deleted %llX: %s", static_cast<unsigned long long>(id), b ? "now in your carriers" : "already gone");
            continue;
        }
        CallDelete(mgr, b);
        LOG("[floor] deleted %llX (B %p), a mirror made for the host's piece", static_cast<unsigned long long>(id), b);
    }
    g_to_delete.clear();
}

std::uint32_t RandomReq() {
    LARGE_INTEGER q;
    QueryPerformanceCounter(&q);
    std::uint64_t x = static_cast<std::uint64_t>(q.QuadPart) ^ (GetTickCount64() << 21) ^ GetCurrentProcessId();
    x ^= x >> 33, x *= 0xFF51AFD7ED558CCDull, x ^= x >> 33;  // mixed: two connections never start close
    return static_cast<std::uint32_t>(x) | 1;
}

// OwnerOf's table: this world's record id -> who put the piece down (host: g_owner; guest: its ground mirrors, as the
// host's newest snapshot says). Replaced whole after every poll; read by the label hook on any thread.
SRWLOCK g_owners_lock = SRWLOCK_INIT;
struct PutDown {
    Dropper who;
    std::array<double, 3> at;
};
std::unordered_map<std::uint64_t, PutDown> g_owners_pub;
std::unordered_map<std::uint64_t, StorageAccess> g_storage_pub;
std::unordered_map<std::uint64_t, std::uint64_t> g_links_pub;  // OrderLinkOf's
std::unordered_map<std::uint64_t, LostOrder> g_lost_pub;       // LostOrderOf's
void PublishOwners() {
    std::unordered_map<std::uint64_t, StorageAccess> storage;
    std::unordered_map<std::uint64_t, PutDown> table;
    std::unordered_map<std::uint64_t, std::uint64_t> links;
    std::unordered_map<std::uint64_t, LostOrder> lost;
    if (g_role == Role::host) {
        for (const auto& [id, at] : g_loose_ids) {
            auto it = g_owner.find(id);
            if (it != g_owner.end() && it->second.last.VisibleTo(0, 0) && !g_held.count(id))
                table.emplace(id, PutDown{it->second.last, at});
        }
    } else {
        for (const auto& [host_id, m] : g_mirrors) {
            if (m.local_id && m.stored) {
                const bool confirmed = StoredGrant(m.in_snapshot, m.entry.flags,
                                                   g_book.HasOpen(host_id, net::ClaimOp::store));
                storage[m.local_id] = confirmed ? StorageAccess::granted : StorageAccess::pending;
            }
            if (m.local_id && m.entry.link && !posts::PerSaveOrder(m.entry.link)) links[m.local_id] = m.entry.link;
            if (m.local_id && posts::OwnLostParcel(m.entry.link)) lost[m.local_id] = {m.entry.link & kLinkMask, m.entry.dest};
            const int owner = net::GroundOwner(m.entry.flags);
            if (m.local_id && m.in_snapshot && owner >= 0 && m.state == MState::ground && !m.entry.dropper.empty())
                table[m.local_id] = {Dropper{owner, 0, m.entry.dropper}, {m.entry.place.pos[0], m.entry.place.pos[1], m.entry.place.pos[2]}};
        }
    }
    AcquireSRWLockExclusive(&g_owners_lock);
    g_owners_pub.swap(table);
    g_storage_pub.swap(storage);
    g_links_pub.swap(links);
    g_lost_pub.swap(lost);
    ReleaseSRWLockExclusive(&g_owners_lock);
}

// ---- Cargo on its way (net/flight.hpp): what leaves the host's hands is seen by the guests all the way, not only where it was first and
// where it lies. The guest's copy of the piece is led along the host's way. Nothing here makes, takes or gives away a piece: the list and
// the claims do that. A guest's own throw is told when it lies still, as before (GuestOwnDrops).
struct Out {  // host
    net::Flight f;
    net::FlightRest rest;
    ULONGLONG sampled = 0, sent = 0;
};
std::unordered_map<std::uint64_t, Out> g_out;
struct Led {  // guest, by the host's id
    net::Path path;
    double newest = 0;
    bool ended = false, moved = false;
    ULONGLONG heard = 0;
};
std::unordered_map<std::uint64_t, Led> g_led;
std::vector<std::uint64_t> g_flight_carried;  // host: carried in the frame before
ULONGLONG g_flight_ms = 0;
int g_flight_logs = 0;

void HostFlights(void* mgr, ULONGLONG now) {
    for (const std::uint64_t id : g_flight_carried)
        if (std::find(g_carried_now.begin(), g_carried_now.end(), id) == g_carried_now.end() && g_out.size() < net::kFlightsMost)
            if (void* b = ById(mgr, id); b && !Rd<void*>(b, kSlot)) g_out.try_emplace(id).first->second.f.id = id;
    g_flight_carried = g_carried_now;
    for (auto it = g_out.begin(); it != g_out.end();) {
        Out& o = it->second;
        void* b = ById(mgr, it->first);
        WorldTransform t{};
        if (!b || Rd<void*>(b, kSlot) || !game::ReadMemory(static_cast<char*>(b) + kTransform, &t, sizeof(t))) {
            it = g_out.erase(it);  // caught, on a truck, or gone: the list says what became of it
            continue;
        }
        const bool ended = o.rest.Step(now, t.pos);
        if (ended || now - o.sampled >= net::kFlightSampleMs) {
            o.sampled = now;
            net::PathPoint p;
            p.ms = static_cast<double>(static_cast<std::uint32_t>(now));
            std::copy(std::begin(t.pos), std::end(t.pos), p.pos);
            std::copy(std::begin(t.rot), std::end(t.rot), p.rot);
            o.f.way.push_back(p);
            if (o.f.way.size() > net::kFlightMoments) o.f.way.erase(o.f.way.begin());
        }
        o.f.ended = ended;
        if (ended || now - o.sent >= net::kFlightSendMs) o.sent = now, session::QueueFlight(net::EncodeFlight(o.f));
        if (ended && g_flight_logs++ < 40) LOG("[flight] %llX left your hands and lies at %.1f %.1f %.1f", static_cast<unsigned long long>(it->first), t.pos[0], t.pos[1], t.pos[2]);
        it = ended ? g_out.erase(it) : std::next(it);
    }
}

void GuestFlights(void*, ULONGLONG now) {
    const double dt = g_flight_ms ? static_cast<double>(std::min<ULONGLONG>(now - g_flight_ms, 100)) : 0;
    g_flight_ms = now;
    for (auto it = g_led.begin(); it != g_led.end();) {
        Led& l = it->second;
        net::PathPoint p;
        const bool any = l.path.Sample(dt, &p);
        const bool over = !any || (l.ended ? p.ms >= l.newest : now - l.heard > 1000);
        const auto found = g_mirrors.find(it->first);
        Mirror* m = found != g_mirrors.end() ? &found->second : nullptr;
        if (any && m && m->b && m->state == MState::ground && m->in_slot.streak == 0 && Rd<std::uint64_t>(m->b, kId) == m->local_id && !Rd<void*>(m->b, kSlot)) {
            WorldTransform t{};
            std::copy(std::begin(p.pos), std::end(p.pos), t.pos);
            std::copy(std::begin(p.rot), std::end(p.rot), t.rot);
            CallSetTransform(m->b, &t);
            std::memcpy(m->last_pos, t.pos, sizeof(m->last_pos));
            m->still_since = now;
            m->wear_known = false;  // what this copy hits on the way is not its wear: the host's counts
            l.moved = true;
        }
        if (over && g_flight_logs < 40 && l.heard) {
            ++g_flight_logs;
            LOG("[flight] the host's %llX %s: %s", static_cast<unsigned long long>(it->first), l.ended ? "lies" : "was not heard of any more",
                l.moved ? "shown on its way" : "NOT shown, no copy of it here in time");
            l.heard = 0;
        }
        it = over ? g_led.erase(it) : std::next(it);
    }
}

void TakeFlights(ULONGLONG now) {
    std::vector<net::Flight> in;
    session::TakeFlights(&in);
    static std::unordered_map<std::uint64_t, double> s_done;  // by id: the last moment of one that ended
    if (s_done.size() > 256) s_done.clear();
    for (const net::Flight& f : in) {
        const double last = f.way.back().ms;
        if (const auto d = s_done.find(f.id); d != s_done.end() && last <= d->second && d->second - last < 60000) continue;
        Led& l = g_led[f.id];
        for (const net::PathPoint& p : f.way) l.path.Add(p);
        l.newest = std::max(l.newest, last), l.ended = f.ended, l.heard = now;
        if (f.ended) s_done[f.id] = last;
    }
}

void ResetMaps() {
    for (GuestView& v : g_views) v = GuestView{};
    g_held.clear(), g_hooked.clear(), g_followups.clear(), g_host_deletes.clear(), g_host_creates.clear(), g_host_handins.clear(), g_off_body.clear(), g_left_pieces.clear(), g_host_asks.clear();
    g_saved_pending.clear();
    g_mirrors.clear(), g_by_local.clear(), g_snap = net::Ground{}, g_snap_new = false;
    g_mission_not_made.clear();
    g_bed_ids.clear(), g_bed_places.clear();
    g_own_drops.clear(), g_own_sent.clear(), g_carried_prev.clear(), g_carried_now.clear();
    g_made_for.clear(), g_on_mule.clear(), g_lost_to.clear();
    g_extra.clear(), g_was_in_slot.clear(), g_own_picked.clear();
    g_owner.clear(), g_loose_ids.clear(), g_host_left.clear();
    g_out.clear(), g_led.clear(), g_flight_carried.clear();
    g_book.Reset(RandomReq());
    g_to_delete.clear(), g_abandoned.clear(), g_delivered.clear(), g_refused.clear();
    {
        std::lock_guard<std::mutex> l(g_handed_mu);
        g_opened_terminal = 0, g_offered.clear();
    }
    g_corrections_logged = 0;
    PublishSaveView();
    PublishOwners();
}

bool HaveAddresses() {
    const game::Addresses& a = Get();
    const char* missing = !a.baggage_manager         ? "baggage_manager"
                          : !a.baggage_move_into     ? "baggage_move_into"
                          : !a.baggage_detach        ? "baggage_detach"
                          : !a.baggage_set_transform ? "baggage_set_transform"
                          : !a.baggage_request       ? "baggage_request"
                          : !a.baggage_request_init  ? "baggage_request_init"
                          : !a.baggage_delete        ? "baggage_delete"
                          : !a.baggage_item_by_name  ? "baggage_item_by_name"
                          : !a.baggage_slot_by_type  ? "baggage_slot_by_type"
                          : !a.menu_work_global      ? "menu_work_global"
                                                     : nullptr;
    if (missing) {
        g_off = true;
        LOG("[floor] shared floor off: the game address %s was not found", missing);
    }
    return !missing;
}

// Gives back what this connection changed (held records, mirrors), then forgets it. False: not yet (the world is not
// ready or the lock is busy): tried again next frame.
bool Finish(void* mgr, bool ready, ULONGLONG now) {
    if (!ready) return false;
    if (g_role == Role::host) {
        const std::size_t held = g_held.size();
        g_restore_owner = 0;
        if (!g_held.empty() && !RunLocked(mgr, &HostRestore, now)) return false;
        // No next host tick after the last guest leaves. Finish deferred moves
        // outside the lock before ResetMaps clears the queue.
        DrainOffBody();
        if (!g_off_body.empty()) return false;
        StoreLeft();
        if (!g_host_deletes.empty()) RunUnlocked(mgr, &HostDeletes, now);
        LOG("[floor] last guest left: %zu held record(s) back on the floor", held);
    } else {
        const std::size_t mirrors = g_mirrors.size();
        if ((mirrors || !g_extra.empty()) && !RunLocked(mgr, &GuestRestoreLocked, now)) return false;
        if (!g_refused.empty()) GuestRefused(now, "Not connected: the host's cargo you carried lies where you stood");
        if (!g_refused.empty()) return false;  // a menu is open, or the lock is busy
        RunUnlocked(mgr, &GuestDeletes, now);
        LOG("[floor] off (connection %u ended): %zu mirror(s) handled", g_conn, mirrors);
    }
    auto hidden = std::move(g_extra);  // a visit's: out of sight until the host's list is here again
    ResetMaps();
    g_extra = std::move(hidden);
    g_active = false;
    return true;
}

// Host: ends the view of guest `slot` (it left, reconnected or loads this world anew): what it held returns here, then the
// view starts over. False: not yet (the world is not ready or the lock is busy): tried again next frame.
bool EndView(void* mgr, bool ready, int slot, ULONGLONG now) {
    std::size_t held = 0;
    for (const auto& [id, h] : g_held) held += h.owner == slot;
    if (held) {
        if (!ready) return false;
        g_restore_owner = slot;
        const bool ran = RunLocked(mgr, &HostRestore, now);
        g_restore_owner = 0;
        if (!ran) return false;
        if (!g_host_deletes.empty()) RunUnlocked(mgr, &HostDeletes, now);
        PublishSaveView();
    }
    LOG("[floor] guest %d's floor view ends (it left or reconnected): %zu held record(s) processed",
        slot, held);
    g_views[slot] = GuestView{};
    return true;
}

// Host, every frame: views of guests no longer served (or with a new connection) end; newly served guests get one.
void UpdateViews(void* mgr, bool ready, ULONGLONG now) {
    const unsigned mask = session::FloorGuests();
    unsigned before = 0;
    std::uint32_t conn_before[4] = {}, conn_now[4] = {};
    for (int s = 1; s <= 3; ++s) {
        if (g_views[s].served) before |= 1u << s;
        conn_before[s] = g_views[s].conn;
        conn_now[s] = session::FloorGuestConnection(s);
    }
    const unsigned ending = ViewsToEnd(before, mask, conn_before, conn_now) | (g_views_anew & before);
    for (int s = 1; s <= 3; ++s) {
        if ((ending & (1u << s)) && !EndView(mgr, ready, s, now)) continue;  // still ending: next frame
        g_views_anew &= ~(1u << s);
        GuestView& v = g_views[s];
        if (!v.served && (mask & (1u << s))) {
            v = GuestView{};
            v.served = true;
            v.conn = conn_now[s];
            std::vector<net::FloorClaim> old;  // from before: open ones are sent again
            session::TakeFloorClaims(s, &old);
            g_guest_pose[s].have = false;  // the next pose with a character (about 30 a second) sets it again
            LOG("[floor] guest %d's floor view starts (connection %u)", s, conn_now[s]);
        }
    }
}

// Context L: what LeaveCopies hid stays so until the floor's own polls look after it.
void KeepArrivedHidden(void* mgr, ULONGLONG) {
    for (const auto& [id, x] : g_extra) {
        void* b = x.aside ? ById(mgr, id) : nullptr;
        if (!b || Rd<void*>(b, kSlot) || RecordHidden(b)) continue;
        const bool ok = HideRecord(b, true);
        static int s_logs = 0;
        if (s_logs++ < 40) LOG("[floor] %llX came into sight again after the arrival: %s", static_cast<unsigned long long>(id), ok ? "hidden" : "could NOT be hidden");
    }
}

}  // namespace

void NotePartnerPose(const net::Pose& pose) {
    g_elsewhere = (pose.flags & net::Pose::kElsewhere) != 0;
    if (g_elsewhere) g_have_partner = false;
    if (!(pose.flags & net::Pose::kHasEntity)) return;  // loading: keep the last place they stood
    g_partner = pose;
    g_have_partner = true;
}

void NoteGuestPose(int slot, const net::Pose& pose) {
    if (slot >= 1 && slot <= 3 && (pose.flags & net::Pose::kElsewhere)) g_guest_pose[slot].have = false;  // no place on this map
    if (slot < 1 || slot > 3 || !(pose.flags & net::Pose::kHasEntity)) return;  // loading: keep the last place they stood
    g_guest_pose[slot] = {pose, true};
}

void Install(const std::wstring& ini) {
    g_receipts_enabled = !ini.empty();
    if (g_receipts_enabled) {
        const bool host_ok = g_host_receipts.Load(ini + L".host.cargo", true);
        g_guest_receipts_file = ini + L".guest.cargo";
        const bool guest_ok = g_guest_receipts.Load(g_guest_receipts_file, false);
        if (!host_ok || !guest_ok) LOG("[floor] unreadable ownership file ignored (host %d, guest %d)", host_ok, guest_ok);
    }
    if (!Get().baggage_save_record) {
        LOG("[floor] no save view (baggage_save_record not found): the host refuses the guest's pick-ups");
        return;
    }
    g_save_view = hooks::Create("baggage_save_record", Get().baggage_save_record, &SaveRecordDetour, &g_save_record);
}

bool GuestSavesSafe() { return SaveViewIn(); }

void GuestLoadsWorld(int slot) { g_views_anew |= 1u << slot; }

void OwnReceipts(bool own) {
    if (!g_receipts_enabled) return;
    if (!own) g_guest_receipts.Flush();
    if (!g_guest_receipts.Load(own ? g_guest_receipts_file : std::wstring{}, false)) LOG("[floor] unreadable ownership file ignored (guest)");
}

void Reset() {
    ResetMaps();
    session::PublishFloorClaims({});
    g_active = false;
    g_stash_cached = false, g_stash_logged = false;
}

// The game's list of what glows in a delivery area (manager +0xE0 / +0xE8, docs/re/delivery-glow.md) is made when you enter one, and each
// piece on it is lit every frame: one put out of sight since glowed on the ground with nothing in it (the owner, 2026-12-30).
void HiddenDoNotGlow(void* mgr, unsigned long long now) {
    constexpr std::size_t kGlowing = 0xE0;
    static unsigned long long s_ask = 0;
    if (s_ask && now >= s_ask) {
        s_ask = 0;
        selfcheck::Ask("hidden-glow", "Cargo was put out of sight here. Is the ground free of its glow?");
    }
    const auto n = Rd<std::int32_t>(mgr, kGlowing);
    void** list = Rd<void**>(mgr, kGlowing + 8);
    const auto out = [](void* b) { return b && !Rd<void*>(b, kSlot) && RecordHidden(b); };
    if (!list || n <= 0 || n > 256) return;
    bool any = false;
    for (std::int32_t i = 0; i < n && !any; ++i) any = out(Rd<void*>(list, std::size_t(i) * 8));
    if (!any) return;
    auto* lock = reinterpret_cast<PSRWLOCK>(static_cast<char*>(mgr) + kLock);
    if (!TryAcquireSRWLockExclusive(lock)) return;  // next frame
    std::int32_t kept = 0;
    if (Rd<std::int32_t>(mgr, kGlowing) == n && Rd<void**>(mgr, kGlowing + 8) == list) {
        for (std::int32_t i = 0; i < n; ++i)
            if (void* b = list[i]; !out(b)) list[kept++] = b;
        game::WriteMemory(static_cast<char*>(mgr) + kGlowing, &kept, sizeof(kept));
        LOG("[floor] %d hidden piece(s) of %d no longer glow in the delivery area", n - kept, n);
        s_ask = now + 5000;
    }
    ReleaseSRWLockExclusive(lock);
}

void Tick(void* local_entity, unsigned long long now) {
    if (g_retry_receipts && now >= g_retry_receipts) { g_retry_receipts = 0; FlushReceipts(now); }
    if (g_off) {
        // After a fault: once, give back what the connection changed (held records, mirrors), with the same checks.
        if (g_salvage && g_active && local_entity && !game::InPartnerScope()) {
            void* mgr = nullptr;
            game::ReadMemory(Get().baggage_manager, &mgr, 8);
            if (mgr && mgr == g_mgr && local_entity == g_entity && !game::ReadGameState().loading) {
                g_salvage = false;
                LOG("[floor] after the fault: giving back what this connection changed");
                if (!Finish(mgr, true, now)) LOG("[floor] could not give it back (lock busy): left as it is");
            }
        }
        return;
    }
    static bool s_checked = false;
    if (!s_checked) {
        s_checked = true;
        if (!HaveAddresses()) return;
    }
    if (game::InPartnerScope()) return;

    // The floor's partner: on the host the floor guest, on a guest the host while it is the floor guest (session.hpp).
    const bool wanted = session::Active() && session::FloorPartnerConnected() && session::SharedFloor();
    if (!g_active && !wanted && g_left.empty()) {
        g_need_settle = true;  // nothing to do; the first frame of a session waits for the world like after a load
        return;
    }
    void* mgr = nullptr;
    game::ReadMemory(Get().baggage_manager, &mgr, 8);
    const char* ws = Rd<const char*>(Get().menu_work_global, 0);
    // World ready: not loading, a local character (none while loading or dead), the manager set up. A load or a death
    // is never read as pieces gone: all floor work stops, then waits kSettleMs for the world's pieces to stream in.
    const auto state = game::ReadGameState();
    if (state.hi & (1ull << 3)) {  // title screen: never carry a reservation into a different campaign
        g_left.clear(), g_used_up.clear();
        if (g_active) {
            ResetMaps();
            g_active = false;
            LOG("[floor] title screen: cleared session cargo reservations");
        }
        g_need_settle = true;
        return;
    }
    const bool loading = !local_entity || !mgr || state.loading || !Rd<void*>(mgr, kMgrReady);
    if (!loading) HiddenDoNotGlow(mgr, now);
    // Another save at the host: nothing is reserved in it, and the guests load it too. Not after a death (the same world).
    if ((g_active || !g_left.empty() || !g_used_up.empty()) && g_role == Role::host && session::MyPlayer() == 0 && session::World() != g_world) {
        LOG("[floor] another world: %zu held piece(s) of the last one forgotten", g_held.size());
        g_left.clear(), g_used_up.clear();
        ResetMaps();
        g_active = false;
        g_need_settle = true;
    }
    if (loading || mgr != g_mgr || local_entity != g_entity) {
        if (mgr != g_mgr || local_entity != g_entity || !g_need_settle) {
            g_off_body.clear();  // slot addresses are only valid in their original world
            g_left_pieces.clear();
            if (g_active && g_role == Role::host && !g_held.empty()) {
                if (!g_need_settle) LOG("[floor] load: reserving %zu held piece(s) without body pointers", g_held.size());
                for (auto& [id, h] : g_held) SuspendHeld(h);
                // Publishing the normal save view here can walk the previous manager's hand-ins.
                game::SetUnlabelled({});
                game::SetUnmarked({});
                AcquireSRWLockExclusive(&g_view_lock);
                g_view.clear();
                ReleaseSRWLockExclusive(&g_view_lock);
            }
            g_stash_cached = false, g_stash_logged = false;  // re-cached per load
            for (GuestView& v : g_views) v.ground.clear(), v.polls = 0;  // host: pointers may be stale: gathered again
            for (auto& [id, h] : g_used_up) SuspendHeld(h), g_left[id] = h;  // the guest used it up: not back on the floor
            g_used_up.clear();
            g_owner.clear(), g_loose_ids.clear(), g_host_left.clear();  // the world's records are read again from the save
            PublishOwners();
        }
        g_mgr = mgr, g_entity = local_entity;
        g_need_settle = true;
        if (loading) return;
    }
    if (g_need_settle) {
        g_need_settle = false;
        g_settle_until = now + kSettleMs;
        g_first_poll_after_load = true;
        if (g_active) LOG("[floor] the world changed (a load): floor work waits %llu s, then every entry is checked again",
                          kSettleMs / 1000);
    }
    if (!g_active && !g_extra.empty() && visit::Visiting()) RunLocked(mgr, &KeepArrivedHidden, now);
    if (now < g_settle_until) return;
    const bool in_menu = Rd<std::uint8_t>(ws, 0xC7250) != 0;  // the cargo menu's copy world: skip (spec "Edge cases")
    const bool ready = !in_menu;

    // The session: a connection with shared_floor on, our role known; a new connection resets every map.
    const bool connected = wanted;
    const std::uint32_t conn = session::FloorConnection();
    if (g_active && (!connected || conn != g_conn)) {
        if (!Finish(mgr, ready, now)) return;
    }
    if (!g_active) {
        if (!connected) {  // the last guest left with pieces that are not back in this world yet
            if (ready && !g_left.empty() && RunLocked(mgr, &PutAwayLeft, now) && !g_host_deletes.empty())
                RunUnlocked(mgr, &HostDeletes, now);
            return;
        }
        const auto status = session::GetStatus();
        const CoopRole role = status.role;
        if (role != CoopRole::host && role != CoopRole::guest) return;
        if (role == CoopRole::guest) {
            g_left.clear(), g_used_up.clear();  // from when this game was the host
            if (visit::Apart()) return;         // not in the host's world yet
        }
        // LeaveCopies runs before this: forgotten here, the order's parcel it hid was never shown again, not even when the host put
        // it down (2026-12-28 18:17:23: the guest saw the marker and the name, with nothing there).
        auto hidden = std::move(g_extra);
        ResetMaps();
        g_extra = std::move(hidden);
        if (!g_extra.empty()) LOG("[floor] %zu parcel(s) put out of sight on arrival: shown when the host's lies on the floor", g_extra.size());
        g_role = role == CoopRole::host ? Role::host : Role::guest;
        g_conn = conn;
        g_world = session::World();
        g_active = true;
        g_stash_cached = false, g_stash_logged = false;
        g_have_partner = false;  // the next pose with a character (about 30 a second) sets it again
        LOG("[floor] on as %s (connection %u)", RoleName(), conn);
    }

    // Host: each served guest has its own view; one that left or reconnected gives back only what that guest held.
    if (g_role == Role::host) UpdateViews(mgr, ready, now);

    // Drain the session's mailboxes every frame, even when this frame does no work.
    if (g_role == Role::host) {
        for (int slot = 1; slot <= 3; ++slot) {
            std::vector<net::FloorClaim> in;
            session::TakeFloorClaims(slot, &in);
            GuestView& v = g_views[slot];
            // Only for the view of this connection (one still ending keeps none: its guest starts over).
            if (v.served && v.conn == session::FloorGuestConnection(slot) && v.claims_in.size() < 512)
                v.claims_in.insert(v.claims_in.end(), in.begin(), in.end());
        }
    } else {
        net::Ground g;
        if (session::TakeGround(&g)) g_snap = std::move(g), g_snap_new = true;
        if (visit::Apart()) {  // this is not the host's world
            g_snap = net::Ground{}, g_snap_new = false;
            return;
        }
    }
    if (!ready) return;

    WorldTransform me{};
    if (!game::GetWorldTransform(local_entity, &me)) return;
    std::memcpy(g_me, me.pos, sizeof(g_me));

    {  // what the player carries now (reads only, outside the lock): its drops (NEW_DROP; the host: owners)
        std::vector<const char*> recs;
        game::CarriedRecords(local_entity, &recs);
        g_carried_now.clear();
        for (const char* b : recs) g_carried_now.push_back(Rd<std::uint64_t>(b, kId));
    }
    if (g_role == Role::host) {
        for (int slot = 0; slot < 4; ++slot) {
            const auto generation = slot ? g_views[slot].conn : 0u;
            auto name = net::SanitizeName(session::DisplayName(slot));
            if (slot && generation != session::FloorGuestConnection(slot)) name.clear();
            g_porters[slot] = {slot, generation, std::move(name)};
        }
    }
    if (g_role == Role::guest) TakeFlights(now);
    if (g_role == Role::host ? !g_out.empty() || g_flight_carried != g_carried_now : !g_led.empty())
        RunLocked(mgr, g_role == Role::host ? &HostFlights : &GuestFlights, now);
    else g_flight_ms = 0;
    if (g_off) return;
    g_beds = vehicleprobe::Beds();
    ++g_lock_tries;
    const bool ran = RunLocked(mgr, g_role == Role::host ? &HostLocked : &GuestLocked, now);
    if (!ran) ++g_lock_busy;
    if (now - g_lock_log_ms >= 10000) {
        if (g_lock_busy) LOG("[floor] manager lock busy in %d of %d polls in the last %llu s", g_lock_busy, g_lock_tries,
                             g_lock_log_ms ? (now - g_lock_log_ms) / 1000 : 10);
        g_lock_log_ms = now, g_lock_tries = g_lock_busy = 0;
    }
    FlushReceipts(now);
    if (!g_make_later.empty()) RunUnlocked(mgr, &MakeLater, now);
    if (!g_pick_later.empty()) RunUnlocked(mgr, &PickLater, now);
    if (g_off || !ran) return;
    if (g_role == Role::host) {
        HostBodies(now);
        if (!g_host_deletes.empty()) RunUnlocked(mgr, &HostDeletes, now);
        if (!g_host_creates.empty()) RunUnlocked(mgr, &HostCreates, now);
        if (!g_saved_pending.empty()) RunUnlocked(mgr, &ApplySavedPending, now);
        HostOwnHandIn();
        HostHandIns(now);
        HostAsks(now);
        HostPublish(now);
        PublishSaveView();
    } else {
        RunUnlocked(mgr, &GuestCreates, now);
        if (!g_off) GuestBeds(now);
        if (!g_delivered.empty()) GuestDelivered();
        if (!g_refused.empty()) GuestRefused(now);
        if (!g_to_delete.empty()) RunUnlocked(mgr, &GuestDeletes, now);
        PublishSaveView();
        GuestClaims(now);
        GuestDriftLog(now);
    }
    PublishOwners();
}

bool MovePiece(void* b, PieceMove how, const WorldTransform* t, void* node, std::string* what, std::uint8_t slot_type) {
    void* mgr = nullptr;
    game::ReadMemory(Get().baggage_manager, &mgr, 8);
    if (!mgr || !b || !Get().baggage_move_into || !Get().baggage_detach || !Get().baggage_set_transform ||
        !Get().baggage_slot_by_type)
        return *what = "an address is missing", false;
    bool ok = false;
    char buf[160];
    // Onto a body: without the manager lock. MoveInto reaches the mission code (0x1224E12 -> 0x139D877), which takes
    // the manager lock itself (0x11DDBFA): with ours held, the game thread waited on itself (host freeze, test
    // 2026-12-13 18:59, hang dump: floor::HostHandIns -> MovePiece -> MoveInto -> lock wait). The game's own pick-ups
    // move pieces into slots without it too (floor-cargo-spec.md (4)).
    if (how == PieceMove::onto) {
        void* to = node ? CallSlotByType(node, slot_type) : nullptr;
        const std::uint8_t r = to ? CallMoveInto(to, b) : 0;
        ok = to && Rd<void*>(b, kSlot) == to;
        std::snprintf(buf, sizeof(buf), "onto the body: slot %p, MoveInto -> %u, %s", to, r, ok ? "there" : "NOT there");
        *what = buf;
        return ok;
    }
    // Out of a body's slot: without the lock too (as onto); the stash below keeps the tested locked path.
    const char* pre = "";
    if (void* s = Rd<void*>(b, kSlot); s && s != g_stash_slot &&
                                       (Rd<std::uint32_t>(b, kFlags) & kConsumedOnDetach) != kConsumedOnDetach) {
        CallDetach(s, b);
        if (Rd<void*>(b, kSlot)) {  // never again under the lock (the 18:59 freeze): left in that slot
            std::snprintf(buf, sizeof(buf), "off the body FAILED: still in slot %p (not retried)", s);
            return *what = buf, false;
        }
        pre = "off the body, ";
    }
    auto* lock = reinterpret_cast<PSRWLOCK>(static_cast<char*>(mgr) + kLock);
    if (!TryAcquireSRWLockExclusive(lock)) return *what = "the manager lock is busy", false;
    g_lock_held = true;
    bool make = false;
    void* slot = Rd<void*>(b, kSlot);
    const auto flags = Rd<std::uint32_t>(b, kFlags);
    if (slot && slot != g_stash_slot) {
        // A concurrent pickup after the unlocked detach belongs to the new carrier.
        std::snprintf(buf, sizeof(buf), "slot changed before lock: left in slot %p", slot);
    } else if (slot && (flags & kConsumedOnDetach) == kConsumedOnDetach) {
        std::snprintf(buf, sizeof(buf), "left in its slot (type %u): flags %08X, taking it out would consume it",
                      Rd<std::uint8_t>(slot, 0), flags);
    } else {
        const std::uint8_t r = slot ? CallDetach(slot, b) : 1;
        const bool loose = !Rd<void*>(b, kSlot);
        if (loose && t) CallSetTransform(b, t);
        // Its entity is made after the lock is let go: made under it, the game thread waited on the lock it held
        // (host freeze 2026-12-13 23:47:11, hang dump: MovePiece -> CallMakeEntity -> 0x11DDAF7 -> lock wait, right
        // after a guest's two drops were granted).
        make = loose && how == PieceMove::down && !Rd<void*>(b, kEntity) && Get().baggage_make_entity &&
               Rd<std::int32_t>(mgr, kNoEntities) == 0;
        ok = loose && HideRecord(b, how == PieceMove::away);
        WorldTransform now_at{};
        game::ReadMemory(static_cast<char*>(b) + kTransform, &now_at, sizeof(now_at));
        std::snprintf(buf, sizeof(buf), "%s%s (Detach -> %u), %s at %.2f %.2f %.2f, entity %p", pre,
                      slot ? "out of its slot" : "loose", r, ok ? (how == PieceMove::away ? "hidden" : "shown") : "FAILED",
                      now_at.pos[0], now_at.pos[1], now_at.pos[2], Rd<void*>(b, kEntity));
    }
    g_lock_held = false;
    ReleaseSRWLockExclusive(lock);
    if (make) CallMakeEntity(b);
    *what = buf;
    return ok;
}

bool LeaveCopies(void* player, unsigned long long now) {
    void* mgr = nullptr;
    game::ReadMemory(Get().baggage_manager, &mgr, 8);
    if (!mgr || !player) return false;
    if (handinprobe::HandInBusy()) return false;
    g_copied.clear();
    for (const std::size_t offset : {kLiveCount, std::size_t{0x80}}) {
        const auto n = Rd<std::int32_t>(mgr, offset);
        void* const* list = Rd<void* const*>(mgr, offset + 8);
        for (std::int32_t i = 0; list && i < n && i < 0x8000; ++i)
            if (const auto id = Rd<std::uint64_t>(Rd<void*>(list, std::size_t(i) * 8), kId)) g_copied.insert(id);
    }
    std::vector<const char*> recs;
    game::CarriedRecords(player, &recs);
    std::vector<std::uint64_t> ids;  // looked up again one by one: a piece in a stack may move when another goes
    for (const char* b : recs)
        if (CopiedCargo(Rd<const void*>(b, kItem))) ids.push_back(Rd<std::uint64_t>(b, kId));
    int hidden = 0, deleted = 0, stay = 0;
    for (const std::uint64_t id : ids) {
        void* b = ById(mgr, id);
        if (!b || !Rd<void*>(b, kSlot)) continue;
        const bool order = Rd<std::uint64_t>(b, kMission) != 0;
        const auto name = Rd<std::uint32_t>(Rd<void*>(b, kItem), kItemName);
        std::string what;
        if (void* e = EntityOf(b)) game::SetEntityHidden(e, true), HideTree(e, true, 0);  // before it is loose: it was seen to fall off (2026-12-28)
        const bool out = MovePiece(b, PieceMove::away, nullptr, nullptr, &what);
        if (void* e = Rd<void*>(b, kSlot) ? EntityOf(b) : nullptr) game::SetEntityHidden(e, false), HideTree(e, false, 0);  // it stays on you
        if (!out && what.find("the manager lock is busy") != std::string::npos) {
            if (Rd<void*>(b, kSlot)) return false;  // next frame, with what is left
            HideRecord(b, true);                    // off the body already: it must not lie there
        }
        std::erase(g_carried_prev, id), std::erase(g_carried_now, id);  // not a drop of yours
        LOG("[floor] the host's cargo copied to you, %llX (name %08X): %s, %s", static_cast<unsigned long long>(id), name, what.c_str(),
            Rd<void*>(b, kSlot) ? "it stays" : order ? "out of sight, its order keeps it" : "deleted next");
        if (Rd<void*>(b, kSlot)) {
            ++stay;
        } else if (order) {
            WorldTransform at{};
            game::ReadMemory(static_cast<char*>(b) + kTransform, &at, sizeof(at));
            g_extra[id] = Extra{{at.pos[0], at.pos[1], at.pos[2]}, name, now, true}, ++hidden;
        } else {
            CallDelete(mgr, b), ++deleted;
        }
    }
    LOG("[floor] arrived in the host's world: %d order parcel(s) put out of sight, %d other piece(s) deleted, %d could NOT be taken off you",
        hidden, deleted, stay);
    return true;
}

void NoteHandedIn(std::uint64_t record_id, std::uint32_t terminal) {
    std::lock_guard<std::mutex> l(g_handed_mu);
    if (g_handed_in.size() < 256) g_handed_in.push_back({record_id, terminal});
}

void NoteTerminalOpened(std::uint32_t terminal, std::vector<std::uint64_t> offered) {
    std::lock_guard<std::mutex> l(g_handed_mu);
    g_opened_terminal = terminal, g_offered = std::move(offered);
}

bool PieceHidden(const void* b) { return !Rd<void*>(b, kSlot) && RecordHidden(b); }

void* HostPieceOnBody(std::uint32_t key) {
    if (g_role != Role::host) return nullptr;
    for (const auto& [id, h] : g_held) {
        if (!h.on_slot || static_cast<std::uint32_t>(id) != key) continue;
        void* b = ById(g_mgr, id);
        return b && Rd<void*>(b, kSlot) == h.on_slot ? b : nullptr;
    }
    return nullptr;
}

int HostPieceSlot(std::uint32_t key) {
    if (g_role != Role::host) return -1;
    for (const auto& [id, h] : g_held)
        if (h.on_slot && static_cast<std::uint32_t>(id) == key) return Rd<std::uint8_t>(h.on_slot, 0);
    return -1;
}

void TakeOffBody(int slot) {
    if (g_role != Role::host) return;
    DrainOffBody();  // what it held is on its way to the floor
    for (auto& [id, h] : g_held) {
        void* b = h.owner == slot && h.on_slot ? ById(g_mgr, id) : nullptr;
        if (!b || Rd<void*>(b, kSlot) != h.on_slot) continue;
        std::string what;
        bool ok = false;
        for (int i = 0; i < 20 && !ok; ++i) {  // the manager lock may be held for a moment
            if (i) Sleep(1);
            ok = MovePiece(b, PieceMove::away, nullptr, nullptr, &what);
        }
        if (Rd<void*>(b, kSlot) != h.on_slot) h.on_slot = nullptr;
        LOG("[floor] your piece %llX comes off guest %d's body before it goes: %s", static_cast<unsigned long long>(id), slot,
            what.c_str());
    }
}

int LetGoOfLoose(const std::vector<void*>& children) {
    void* mgr = nullptr;
    game::ReadMemory(Get().baggage_manager, &mgr, 8);
    int n = 0;
    for (const std::size_t offset : {kLiveCount, std::size_t{0x80}}) {
        const auto count = Rd<std::int32_t>(mgr, offset);
        void* const* list = Rd<void* const*>(mgr, offset + 8);
        for (std::int32_t i = 0; list && i < count && i < 0x8000; ++i) {
            const void* b = Rd<const void*>(list, std::size_t(i) * 8);
            void* e = b && !Rd<void*>(b, kSlot) && !(Rd<std::uint32_t>(b, kFlags) & 2) ? EntityOf(b) : nullptr;  // 2: a display copy, goes with it
            if (!e || std::find(children.begin(), children.end(), e) == children.end() || !Rd<void*>(e, 0x80)) continue;
            const bool ok = game::ClearEntityParent(e) && !Rd<void*>(e, 0x80);
            n += ok;
            LOG("[floor] loose piece %llX hung on a body that goes: %s", static_cast<unsigned long long>(Rd<std::uint64_t>(b, kId)),
                ok ? "let go" : "FAILED to let it go");
        }
    }
    return n;
}

void EmptyBed(void* node, const WorldTransform& at) {
    void* mgr = nullptr;
    game::ReadMemory(Get().baggage_manager, &mgr, 8);
    if (!mgr || !node) return;
    std::vector<std::uint64_t> ids;  // looked up again one by one: a piece in a stack may move when another goes
    for (const std::size_t offset : {kLiveCount, std::size_t{0x80}}) {
        const auto n = Rd<std::int32_t>(mgr, offset);
        void* const* list = Rd<void* const*>(mgr, offset + 8);
        for (std::int32_t i = 0; list && i < n && i < 0x8000; ++i) {
            const void* b = Rd<const void*>(list, std::size_t(i) * 8);
            void* const slot = b ? Rd<void*>(b, kSlot) : nullptr;
            if (slot && PartOf(Rd<void*>(slot, 8), node)) ids.push_back(Rd<std::uint64_t>(b, kId));
        }
    }
    int off = 0;
    for (const std::uint64_t id : ids) {
        void* b = ById(mgr, id);
        void* const slot = b ? Rd<void*>(b, kSlot) : nullptr;
        if (!slot || !PartOf(Rd<void*>(slot, 8), node)) {
            off += b != nullptr;  // listed twice, or moved already
            continue;
        }
        WorldTransform t = at;
        double x = 0, y = 0;
        SpreadOut(off, &x, &y);
        t.pos[0] += x, t.pos[1] += y, t.pos[2] += 0.5;
        std::string what;
        bool ok = false;
        for (int i = 0; i < 20 && !ok; ++i) {  // the manager lock may be held for a moment
            if (i) Sleep(1);
            ok = MovePiece(b, PieceMove::down, &t, nullptr, &what);
        }
        off += !Rd<void*>(b, kSlot);
        LOG("[floor] %llX comes off truck %08X before that goes: %s", static_cast<unsigned long long>(id), BedId(node), what.c_str());
        if (const auto it = g_by_local.find(id); it != g_by_local.end() && !Rd<void*>(b, kSlot))
            if (const auto m = g_mirrors.find(it->second); m != g_mirrors.end() && m->second.state == MState::bed)
                SetState(m->second, MState::ground, "its truck goes");  // the host's list puts it on the next one
    }
}

bool HostTracks(std::uint64_t record_id) {
    return g_role == Role::host && (g_held.count(record_id) || g_used_up.count(record_id) ||
                                    std::any_of(g_off_body.begin(), g_off_body.end(), [&](const OffBody& o) { return o.id == record_id && !o.then_delete; }));
}

StorageAccess StoredMirror(std::uint64_t local_id) {
    AcquireSRWLockShared(&g_owners_lock);
    const auto it = g_storage_pub.find(local_id);
    const auto state = it == g_storage_pub.end() ? StorageAccess::untracked : it->second;
    ReleaseSRWLockShared(&g_owners_lock);
    return state;
}

bool IsHost() { return g_role == Role::host; }

bool GuestsCarry() { return g_role == Role::host && !PiecesOnBodies().empty(); }

void OwnHandIn(const std::vector<std::pair<std::uint64_t, std::uint64_t>>& pieces) {
    if (g_role != Role::host) return;
    for (const auto& [id, order] : pieces)
        if (const auto it = g_held.find(id); it != g_held.end()) score::Carried(order, it->second.owner);
}

bool StowHeld(std::uint64_t host_id, int slot, void* node, std::uint8_t slot_type) {
    const auto it = g_held.find(host_id);
    if (g_role != Role::host || it == g_held.end() || it->second.owner != slot || !it->second.stored || it->second.on_slot)
        return false;
    void* b = ById(g_mgr, host_id);
    if (!b || b != it->second.b || Rd<void*>(b, kSlot)) return false;
    std::string what;
    // For a piece in a MULE post that is marked as told to the missions, the game's cargo update reads its entity without
    // looking whether it has one (DS2.exe+0x11FFA5: crash 2026-12-26 23:47:36). The next pick-up tells them again.
    *reinterpret_cast<std::uint32_t*>(static_cast<char*>(b) + kFlags) &= ~kPicked;
    const bool ok = MovePiece(b, PieceMove::onto, nullptr, node, &what, slot_type);
    LOG("[floor] your piece %llX, taken from guest %d by MULEs, into your MULE post: %s",
        static_cast<unsigned long long>(host_id), slot, what.c_str());
    if (!ok) return false;
    ShowOnBody(b);
    g_held.erase(it);
    PublishSaveView();
    return true;
}

bool HoldFromPost(std::uint64_t host_id, int slot) {
    void* b = g_role == Role::host ? ById(g_mgr, host_id) : nullptr;
    Rec r;
    if (!b || g_held.count(host_id) || !ReadRec(b, &r) ||
        (r.At<std::uint32_t>(kFlags) & kConsumedOnDetach) == kConsumedOnDetach)
        return false;
    std::string what;
    const bool ok = MovePiece(b, PieceMove::away, nullptr, nullptr, &what);
    LOG("[floor] your order piece %llX out of a post, guest %d has it: %s", static_cast<unsigned long long>(host_id), slot,
        what.c_str());
    if (!ok && Rd<void*>(b, kSlot)) return false;  // loose but not hidden yet: the next poll hides it
    const auto link = r.At<std::uint64_t>(kMission);
    g_held[host_id] = {b, Rd<std::uint32_t>(r.At<void*>(kItem), kItemName), link != 0, link, PlaceOf(r), slot};
    PublishSaveView();
    return true;
}

void ForgetStored(std::uint64_t local_id) {
    const auto it = g_by_local.find(local_id);
    if (g_role != Role::guest || it == g_by_local.end()) return;
    const auto mit = g_mirrors.find(it->second);
    if (mit != g_mirrors.end()) LinkHeld(mit->second, false), g_mirrors.erase(mit);
    g_by_local.erase(it);
    PublishOwners();
}

void AdoptTaken(std::uint64_t host_id, std::uint64_t local_id, std::uint64_t link) {
    void* b = g_role == Role::guest ? ById(g_mgr, local_id) : nullptr;
    if (!b || g_by_local.count(local_id) || g_mirrors.count(host_id)) return;
    Mirror& m = g_mirrors[host_id];
    m.host_id = host_id, m.local_id = local_id, m.b = b, m.still_since = GetTickCount64();
    m.entry.host_id = host_id, m.entry.name = Rd<std::uint32_t>(Rd<void*>(b, kItem), kItemName), m.entry.link = link;
    m.entry.flags = net::kGroundMission | net::kGroundHeldByGuest;
    g_by_local[local_id] = host_id;
    SetState(m, MState::held, "the host's order piece, taken out of a post");
}

bool MirrorHostId(std::uint64_t local_id, std::uint64_t* host_id) {
    if (g_role != Role::guest) return false;
    const auto it = g_by_local.find(local_id);
    if (it == g_by_local.end()) return false;
    *host_id = it->second;
    return true;
}

int OwnerOf(std::uint64_t record_id, std::string* dropper) {
    AcquireSRWLockShared(&g_owners_lock);
    const auto it = g_owners_pub.find(record_id);
    const int owner = it == g_owners_pub.end() ? -1 : it->second.who.slot;
    if (dropper) *dropper = owner < 0 ? std::string{} : it->second.who.name;
    ReleaseSRWLockShared(&g_owners_lock);
    return owner;
}

std::vector<DroppedPiece> DroppedPieces() {
    std::vector<DroppedPiece> all;
    AcquireSRWLockShared(&g_owners_lock);
    for (const auto& [id, p] : g_owners_pub) all.push_back({{p.at[0], p.at[1], p.at[2]}, p.who.name});
    ReleaseSRWLockShared(&g_owners_lock);
    return all;
}

LostOrder LostOrderOf(std::uint64_t record_id) {
    AcquireSRWLockShared(&g_owners_lock);
    const auto it = g_lost_pub.find(record_id);
    LostOrder r = it == g_lost_pub.end() ? LostOrder{} : it->second;
    ReleaseSRWLockShared(&g_owners_lock);
    if (!r.handle) {
        const auto link = posts::DisplayLink(record_id);
        if (posts::OwnLostParcel(link)) r.handle = link & kLinkMask;
    }
    if (r.handle && !r.dest) r.dest = posts::Destination(r.handle);
    return r;
}

std::uint64_t OrderLinkOf(std::uint64_t record_id) {
    AcquireSRWLockShared(&g_owners_lock);
    const auto it = g_links_pub.find(record_id);
    const std::uint64_t link = it == g_links_pub.end() ? 0 : it->second;
    ReleaseSRWLockShared(&g_owners_lock);
    if (link) return link;
    const auto post = posts::DisplayLink(record_id);
    return posts::PerSaveOrder(post) ? 0 : post;
}

}  // namespace ds2coop::floor
