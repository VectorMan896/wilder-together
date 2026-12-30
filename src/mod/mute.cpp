#include "mod/mute.hpp"

#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <map>
#include <mutex>
#include <new>
#include <string>
#include <vector>

#include "mod/bodies_logic.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/passenger.hpp"
#include "mod/hazards.hpp"
#include "mod/vehicleprobe.hpp"

namespace ds2coop::game {

namespace {

// The entity's message table (read from the dispatcher 0x160A70 and its builder 0x12D080, docs):
//   +0x2A8 CRITICAL_SECTION taken by every dispatch to this entity
//   +0x2D0 u32 entry count, +0x2D8 entries {u16 message type id, u32 packed: first slot bits 0-13, count bits 14-23}
//   +0x2E0 u32 slot count,  +0x2E8 slots   {receiver | 1, handler(receiver, msg)}
// +0xA0 u32 component count, +0xA8 the components.
constexpr std::ptrdiff_t kLock = 0x2A8, kEntryCount = 0x2D0, kEntries = 0x2D8, kSlotCount = 0x2E0, kSlots = 0x2E8;
constexpr std::ptrdiff_t kComponentCount = 0xA0, kComponents = 0xA8;

// What a muted slot calls instead. The engine's own empty handler (0xA0BF0) is a bare `ret 0` too.
void __fastcall Muted(void*, void*) {}

// The body's DSPlayerEntity.MsgEntityUpdate instead (docs, twenty-second test): the player's animation runs only from
// there (0xDB9EB0 sends the update to its Model [e+0xC8], SkinnedModel.MsgEntityUpdate 0x289880: graph evaluation with
// the message's dt, motion matching, the pose handoff), and the rest of that handler is the local player's logic
// (clock, +0x7508). This does only its model part: flag bit 25 as 0xDB9EB0 does, then the message to the model.
using SendFn = void(__fastcall*)(void* component, void* msg);
// Per body (its slot, from the body table; [0]: one not registered yet, or gone): a pulse on one body ends when THAT
// body's graph has run (puppet.cpp EndPulses), not any body's. Job threads: atomics only.
std::atomic<std::uint64_t> g_model_updates[bodies::kSlots];

struct Seated {
    SRWLOCK lock = SRWLOCK_INIT;
    void* vehicle = nullptr;
    void* local = nullptr;
    net::Seat seat;
};
Seated g_seated[bodies::kSlots];

void __fastcall BodyEntityUpdate(void* entity, void* msg) {
    char* e = static_cast<char*>(entity);
    if (WorldTransform at{}; SeatPlace(SlotOfBody(entity), &at)) PlaceEntity(entity, at);
    _InterlockedOr64(reinterpret_cast<volatile long long*>(e + 0x98), 0x2000000);
    void* model = *reinterpret_cast<void**>(e + 0xC8);
    if (model) reinterpret_cast<SendFn>(game::Get().component_send)(model, msg);
    g_model_updates[SlotOfBody(entity)].fetch_add(1, std::memory_order_relaxed);
}

// The body's removal handlers, wrapped: several parts clear the local player's slots in the global player-state
// object when removed (DSPlayerFacialRigManagerComponent sets +0x226520 to null, the next frame reads it). Removal
// runs later, inside the engine, on whatever thread it is dispatched on: the wrapper restores the slots after each.
struct Wrapped {
    const void* receiver;
    void* handler;
    int slot;  // the body it belongs to (the slot set when it was wrapped): its removal runs as that body's
};
// Grow-only, never reused (an entity whose removal comes late must still find its handler): chunks allocated as
// needed and published before the count that covers them. A body with its child entities wraps about 150 entries,
// so this lasts hundreds of make/remove cycles; when full, F9 refuses (GuardRemoval fails).
constexpr std::size_t kChunk = 1024, kChunks = 256;
std::atomic<Wrapped*> g_chunks[kChunks];
std::atomic<std::size_t> g_removal_count{0};  // written on the game thread only

void __fastcall GuardedRemoval(void* receiver, void* msg) {
    void* handler = nullptr;
    int slot = 1;
    // Newest first: a part of a removed body may share its address with a newer one.
    for (std::size_t i = g_removal_count.load(); i-- > 0 && !handler;) {
        const Wrapped& w = g_chunks[i / kChunk].load()[i % kChunk];
        if (w.receiver == receiver) handler = w.handler, slot = w.slot;
    }
    if (!handler) return;  // not reachable: only slots we wrapped point here
    const BodySlotScope body(slot);  // what its carriers drop is this body's (baggage.cpp)
    const PartnerScope scope;
    const RemovalScope removal;
    PlayerSlots slots;
    SavePlayerSlots(&slots);
    reinterpret_cast<void(__fastcall*)(void*, void*)>(handler)(receiver, msg);
    RestorePlayerSlots(slots, "when removed");
}

bool WrapRemoval(char* slot, const void* receiver, void* handler) {
    const std::size_t i = g_removal_count.load();
    if (i >= kChunk * kChunks) return false;
    Wrapped* chunk = g_chunks[i / kChunk].load();
    if (!chunk) {
        chunk = new (std::nothrow) Wrapped[kChunk];
        if (!chunk) return false;
        g_chunks[i / kChunk].store(chunk);
    }
    chunk[i % kChunk] = {receiver, handler, CurrentBodySlot()};
    g_removal_count.store(i + 1);  // publishes the entry (and its chunk)
    *reinterpret_cast<void**>(slot + 8) = reinterpret_cast<void*>(&GuardedRemoval);
    return true;
}

// The messages sent every frame (or every input / mover step). Anything else (init, removal, queries) still arrives.
const char* const kPerFrame[] = {
    "MsgEntityUpdate",      "MsgEntityPreUpdate", "MsgEntityPostUpdate", "MsgEntityConstantUpdate",
    "MsgPostMoverUpdate",   "MsgHandleInput",     "MsgDsNotify",         "MsgDsBaggageEvent",
    "MsgPostSkinnedModelUpdate", "MsgPostAnimationUpdate",
};
// Parts that keep running: they draw, animate and pose the body. Checked in the exe: none of their per-frame handlers
// reaches the controller's +0x7508 (6 calls deep, following jumps). DSPlayerModelControlComponent applies the body's
// part visibility (its PostUpdate -> 0xEB8A70); the +0x7508 read once blamed on it is DSPlayerInventoryComponent's
// PostUpdate (0xED8350 -> 0xE84EF0; docs, sixteenth test).
const char* const kKeep[] = {
    "SkinnedModel",          "GraphAnimationManager",   "ExternalAnimationComponent", "PoseJointMotionComponent",
    "ProceduralHelpersComponent", "PBDIKComponent",     "ArtPartsShaderVariableComponent", "EyeComponent",
    "DSPlayerFacialRigManagerComponent", "DSPlayerApplyMotionMatchingComponent", "DSMeshAlphaComponent",
    "RagdollComponent",      "CapsuleComponent",        "EffectComponent",         "DSPlayerModelControlComponent",
};

// Single handlers muted besides the per-frame ones. The body is re-placed every frame (MsgEntityTeleported each time):
// DSPlayerMover's handler (0xED7850) writes a player-wide global "last teleport time" (0xA1313F8) and HumanoidMover's
// (0xA26560) only re-places the capsule, which CapsuleComponent's own handler (0x307AB0, kept) already does.
// DSPlayerEntity.MsgEntityPreparing (0xDC1B80) sets the entity's "preparing" flag (+0x98 bit 38) again every frame its
// DSPlayerState is not prepared (0xE03EB0), which on the body (its logic muted) is never: the entity update 0x1B3550 then
// sets byte 0x619B9CF, and a load's final step (0x70BED5) waits for it to be 0: the endless loading screens (2026-12-09).
const char* const kMuteAlso[] = {"DSPlayerMover.MsgEntityTeleported", "HumanoidMover.MsgEntityTeleported",
                                 "DSPlayerEntity.MsgEntityPreparing",
                                 // Parts that attack when the animation says so (docs/re/melee.md): the partner's own
                                 // game makes their hits, the copy shows the move only.
                                 "AnimationAttackEventComponent.MsgAnimationTextEvent",
                                 "DSAnimationAttackTriggerComponent.MsgAnimationEventEnds",
                                 "DSAnimationAttackTriggerComponent.MsgAnimationEventStarts",
                                 "DamageOnAnimationComponent.MsgAnimationTextEvent",
                                 "MeleeDamageComponent.MsgAnimationTextEvent",
                                 "MeleeWeaponComponent.MsgAnimationTextEvent"};

// A handler slot often holds a 5-byte jmp to the real function: followed (up to 3 jumps).
const void* FollowJumps(const void* fn) {
    for (int i = 0; fn && i < 3; ++i) {
        std::uint8_t op = 0;
        std::int32_t rel = 0;
        if (!game::ReadMemory(fn, &op, 1) || op != 0xE9 || !game::ReadMemory(static_cast<const char*>(fn) + 1, &rel, 4))
            break;
        fn = static_cast<const char*>(fn) + 5 + rel;
    }
    return fn;
}

bool InList(const char* name, const char* const* list, std::size_t n) {
    for (std::size_t i = 0; i < n; ++i)
        if (std::strcmp(name, list[i]) == 0) return true;
    return false;
}

template <typename T>
bool Read(const void* base, std::ptrdiff_t off, T* out) {
    return ReadMemory(static_cast<const char*>(base) + off, out, sizeof(T));
}

// A Decima type's name (+0x40); false if unreadable.
bool TypeName(const std::uint8_t* type, char* out, std::size_t size) {
    const char* p = nullptr;
    if (!Read(type, 0x40, &p) || !p || !ReadMemory(p, out, size)) return false;
    out[size - 1] = 0;
    return out[0] != 0;
}

// The Decima type of an engine object: its vtable's first function is `lea rax,[rip+type]; ret`. Only compound
// types (+4 == 4) have the handler table used below.
const std::uint8_t* DecimaType(const void* object) {
    void* vtable = nullptr;
    void* get_type = nullptr;
    std::uint8_t code[8] = {};
    if (!object || !Read(object, 0, &vtable) || !vtable || !Read(vtable, 0, &get_type) || !get_type ||
        !ReadMemory(get_type, code, sizeof(code)) || code[0] != 0x48 || code[1] != 0x8D || code[2] != 0x05 ||
        code[7] != 0xC3)
        return nullptr;
    std::int32_t rel = 0;
    std::memcpy(&rel, code + 3, 4);
    const std::uint8_t* type = static_cast<const std::uint8_t*>(get_type) + 7 + rel;
    std::uint8_t kind = 0;
    return Read(type, 4, &kind) && kind == 4 ? type : nullptr;
}

struct Receiver {
    const void* object;
    const std::uint8_t* type;  // null: unknown, never muted
    char name[64];
    bool keep;
};

// The handler a Decima type has for a message id, as the engine builds its list (0x1016E0): the type's own table
// (+7 count, +0x68 {message type, handler}) first, then its bases (+6 count, +0x58 {base type, u32 offset}),
// depth first; the first entry for the id wins (a derived class's handler replaces the base's). `offset` is where
// in the object the handler's receiver is.
bool FindHandler(const std::uint8_t* type, std::uint16_t id, int depth, const std::uint8_t** msg_out, void** fn_out,
                 std::uint32_t* offset) {
    std::uint8_t count = 0;
    const char* table = nullptr;
    if (depth > 16 || !Read(type, 7, &count) || !Read(type, 0x68, &table)) return false;
    for (std::uint8_t i = 0; table && i < count; ++i) {
        const std::uint8_t* msg = nullptr;
        std::uint16_t msg_id = 0;
        if (Read(table, i * 16, &msg) && msg && Read(msg, 0, &msg_id) && msg_id == id)
            return Read(table, i * 16 + 8, fn_out) && (*msg_out = msg, true);
    }
    std::uint8_t n_bases = 0;
    const char* bases = nullptr;
    if (!Read(type, 6, &n_bases) || !Read(type, 0x58, &bases) || !bases) return false;
    for (std::uint8_t i = 0; i < n_bases; ++i) {
        const std::uint8_t* base = nullptr;
        std::uint32_t base_offset = 0;
        if (!Read(bases, i * 16, &base) || !base || !Read(bases, i * 16 + 8, &base_offset)) continue;
        if (FindHandler(base, id, depth + 1, msg_out, fn_out, offset)) {
            *offset += base_offset;
            return true;
        }
    }
    return false;
}

// The message a slot handles: named only if the receiver's type (or a base) has exactly this handler for this id,
// at this receiver. False otherwise (then the slot is left alone).
bool MessageName(const Receiver& r, std::uintptr_t receiver, std::uint16_t id, void* handler, char* out,
                 std::size_t size) {
    const std::uint8_t* msg = nullptr;
    void* fn = nullptr;
    std::uint32_t offset = 0;
    return FindHandler(r.type, id, 0, &msg, &fn, &offset) && fn == handler &&
           reinterpret_cast<std::uintptr_t>(r.object) + offset == receiver && TypeName(msg, out, size);
}

// The slots that must be muted the first time: logic known to crash on the body (docs, fifth test).
const char* const kMustMute[] = {"DSPlayerEntity.MsgEntityUpdate", "DSPlayerController.MsgEntityUpdate"};

// MsgPrepareForRemoval's runtime id (u16), learned from the body's first mute (where its slots are named).
std::atomic<std::uint32_t> g_removal_id{0x10000};  // none yet

int MuteUnderLock(char* e, const std::vector<Receiver>& receivers, bool first) {
    bool must[std::size(kMustMute)] = {};
    std::uint32_t n_entries = 0, n_slots = 0;
    const char* entries = nullptr;
    char* slots = nullptr;
    if (!Read(e, kEntryCount, &n_entries) || !Read(e, kEntries, &entries) || !Read(e, kSlotCount, &n_slots) ||
        !Read(e, kSlots, &slots) || !entries || !slots || n_entries > 0x1000 || n_slots >= 0x4000) {
        LOG("[mute] the message table of %p does not look as expected (%u entries at %p, %u slots at %p)", e, n_entries,
            entries, n_slots, slots);
        return -1;
    }
    int muted = 0, kept = 0, unknown = 0, wrapped = 0;
    std::int64_t removal_entry = -1;  // the entry of MsgPrepareForRemoval, once a slot of it is named
    for (std::uint32_t i = 0; i < n_entries; ++i) {
        std::uint16_t id = 0;
        std::uint32_t packed = 0;
        if (!Read(entries, i * 8, &id) || !Read(entries, i * 8 + 4, &packed)) return -1;
        const std::uint32_t first_slot = packed & 0x3FFF, count = (packed >> 14) & 0x3FF;
        for (std::uint32_t k = first_slot; k < first_slot + count && k < n_slots; ++k) {
            char* slot = slots + std::size_t{k} * 16;
            std::uintptr_t receiver = 0;
            void* handler = nullptr;
            if (!Read(slot, 0, &receiver) || !Read(slot, 8, &handler)) return -1;
            receiver &= ~std::uintptr_t{1};
            if (!receiver || handler == reinterpret_cast<void*>(&Muted) ||
                handler == reinterpret_cast<void*>(&BodyEntityUpdate) ||
                handler == reinterpret_cast<void*>(&GuardedRemoval))
                continue;
            // The receiver is the entity or a part, or a sub-object of one (a handler a base class has, at its offset).
            const Receiver* r = nullptr;
            char msg[64] = "?";
            for (const Receiver& c : receivers)
                if (c.type && MessageName(c, receiver, id, handler, msg, sizeof(msg))) {
                    r = &c;
                    break;
                }
            // DSPlayerState is a sub-object, not a component, so its slots are not named. Its MsgDsNotify reads the
            // pad-0 Player through the controller (+0x298 -> +0x7508), which the body never gets: a footstep notify
            // the body's footstep effects send it crashed the game (docs/re/crash-player-state-notify.md).
            if (!r && game::Get().player_state_notify && FollowJumps(handler) == game::Get().player_state_notify) {
                *reinterpret_cast<void**>(slot + 8) = reinterpret_cast<void*>(&Muted);
                ++muted;
                LOG("[mute]   muted DSPlayerState.MsgDsNotify (receiver %p, a sub-object)", reinterpret_cast<void*>(receiver));
                continue;
            }
            if (!r) {
                ++unknown;
                LOG("[mute]   ? receiver %p, message id %u, handler %p: left alone", reinterpret_cast<void*>(receiver), id,
                    handler);
                continue;
            }
            char full[130];
            std::snprintf(full, sizeof(full), "%s.%s", r->name, msg);
            if (std::strcmp(msg, "MsgPrepareForRemoval") == 0) {
                removal_entry = i;  // all its slots are wrapped below, named or not
                continue;
            }
            if (!InList(msg, kPerFrame, std::size(kPerFrame)) && !InList(full, kMuteAlso, std::size(kMuteAlso))) continue;
            if (r->keep) {
                ++kept;
                LOG("[mute]   keeps %s.%s", r->name, msg);
                continue;
            }
            void* model = nullptr;
            if (std::strcmp(full, "DSPlayerEntity.MsgEntityUpdate") == 0 && game::Get().component_send &&
                receiver == reinterpret_cast<std::uintptr_t>(e) && Read(e, 0xC8, &model) &&
                game::IsClass(model, "SkinnedModel")) {
                *reinterpret_cast<void**>(slot + 8) = reinterpret_cast<void*>(&BodyEntityUpdate);
                ++muted;
                LOG("[mute]   muted %s, but its model update (animation) still runs", full);
            } else {
                *reinterpret_cast<void**>(slot + 8) = reinterpret_cast<void*>(&Muted);
                ++muted;
                LOG("[mute]   muted %s%s", full,
                    std::strcmp(full, "DSPlayerEntity.MsgEntityUpdate") == 0 ? " (its model is not a SkinnedModel: no animation)" : "");
            }
            for (std::size_t m = 0; m < std::size(kMustMute); ++m) must[m] = must[m] || std::strcmp(full, kMustMute[m]) == 0;
        }
    }
    // Every removal handler of the body, named or not (a part that is not named may still change the player state).
    if (removal_entry >= 0) {
        std::uint32_t packed = 0;
        std::uint16_t id = 0;
        if (!Read(entries, removal_entry * 8, &id) || !Read(entries, removal_entry * 8 + 4, &packed)) return -1;
        g_removal_id.store(id);
        const std::uint32_t first_slot = packed & 0x3FFF, count = (packed >> 14) & 0x3FF;
        for (std::uint32_t k = first_slot; k < first_slot + count && k < n_slots; ++k) {
            char* slot = slots + std::size_t{k} * 16;
            std::uintptr_t receiver = 0;
            void* handler = nullptr;
            if (!Read(slot, 0, &receiver) || !Read(slot, 8, &handler)) return -1;
            receiver &= ~std::uintptr_t{1};
            if (!receiver || handler == reinterpret_cast<void*>(&GuardedRemoval) ||
                handler == reinterpret_cast<void*>(&Muted))
                continue;
            if (!WrapRemoval(slot, reinterpret_cast<const void*>(receiver), handler)) {
                LOG("[mute] too many removal handlers to wrap");
                return -1;
            }
            ++wrapped;
            const char* name = "?";
            for (const Receiver& c : receivers)
                if (reinterpret_cast<std::uintptr_t>(c.object) == receiver) name = c.name;
            LOG("[mute]   removal of %s %p guarded", name, reinterpret_cast<void*>(receiver));
        }
    } else if (first) {
        LOG("[mute] no removal message found in the body's table");
        return -1;
    }
    LOG("[mute] %d per-frame slots muted, %d kept, %d unknown, %d removal handlers guarded (%u messages, %u slots)", muted,
        kept, unknown, wrapped, n_entries, n_slots);
    // A first mute that missed the known-bad slots means the names did not match as expected: the body must not run.
    for (std::size_t m = 0; first && m < std::size(kMustMute); ++m)
        if (!must[m]) {
            LOG("[mute] %s was not found to mute", kMustMute[m]);
            return -1;
        }
    return muted;
}

}  // namespace

namespace {
// Removal handlers of the companions' controllers (Dollman, BB, BB pod and its belt, suits): besides nulling the
// player's fields (+0x226528..+0x226658, restored by the guard) they drop the player's weak links in a second global
// object (0x619C620 +0x28..+0xC8, via 0x2064080): a linked node, which copying bytes back cannot undo. On a child of
// the partner's body they are skipped; the entities they would remove are the body's descendants, removed with it.
const char* const kSkipOnChild[] = {
    "DSPrvrDollManControllerComponent", "DSJacketDollManComponent",         "DSDollManComponent",
    "DSElevenMonthBBControllerComponent", "DSEleBBControllerPhtm",          "DSBBFacialRigManagerWithPhotoMode",
    "DSPrvrBBControllerComponent",      "DSPrvrBBpodControllerComponent",   "DSPrvrBBPodMountBeltControllerComponent",
    "DSPrvrSuitsControllerComponent",
};

// The body's Dollman parts on its child entities run every frame and act on the LOCAL player, not the body: the
// Jacket / Prvr Dollman updates (0xDB0AB0 / 0xDB1B70) find the pad-0 Player through 0xD95DF0 and act when its state
// is 7 (0xDB1310 / 0xDB13C0), like the Odradek scan bug (docs/re/three-player-bugs.md, "Dollman while urinating",
// plan B; issues #23 and #24). Their per-frame handlers are muted on a child of a body (their init and removal still
// run as before). Cost: the copy's Dollman prop does not animate.
const char* const kMuteOnChild[] = {
    "DSDollManComponent", "DSJacketDollManComponent", "DSPrvrDollManControllerComponent",
    "DSPrvrDollmanBeltControllerComponent", "DSDollmanVoiceComponent",
};
const char* const kMuteOnChildAlso[] = {"MsgAnimationEventStarts"};

// Entry `i` of a child's message table: its slots whose receiver is a kMuteOnChild part and whose message is a
// per-frame one (or kMuteOnChildAlso) get Muted. Logged per slot.
void MuteChildPartsUnderLock(const char* entries, char* slots, std::uint32_t n_slots, std::uint32_t i,
                             const std::vector<Receiver>& receivers) {
    std::uint16_t id = 0;
    std::uint32_t packed = 0;
    if (!Read(entries, i * 8, &id) || !Read(entries, i * 8 + 4, &packed)) return;
    const std::uint32_t first_slot = packed & 0x3FFF, count = (packed >> 14) & 0x3FF;
    for (std::uint32_t k = first_slot; k < first_slot + count && k < n_slots; ++k) {
        char* slot = slots + std::size_t{k} * 16;
        std::uintptr_t receiver = 0;
        void* handler = nullptr;
        if (!Read(slot, 0, &receiver) || !Read(slot, 8, &handler)) return;
        receiver &= ~std::uintptr_t{1};
        if (!receiver || handler == reinterpret_cast<void*>(&Muted) || handler == reinterpret_cast<void*>(&GuardedRemoval))
            continue;
        for (const Receiver& c : receivers) {
            if (!c.type || !InList(c.name, kMuteOnChild, std::size(kMuteOnChild))) continue;
            char msg[64] = "?";
            if (!MessageName(c, receiver, id, handler, msg, sizeof(msg))) continue;
            if (InList(msg, kPerFrame, std::size(kPerFrame)) || InList(msg, kMuteOnChildAlso, std::size(kMuteOnChildAlso))) {
                *reinterpret_cast<void**>(slot + 8) = reinterpret_cast<void*>(&Muted);
                LOG("[mute]   muted %s.%s on a child of the body (it acts on your player)", c.name, msg);
            }
            break;
        }
    }
}

// A child entity of the body: every slot of its MsgPrepareForRemoval entry (found by the id the body's mute learned,
// not by name) is wrapped, or skipped for kSkipOnChild; the per-frame slots of kMuteOnChild parts are muted. Nothing
// else is touched. The count of removal handlers wrapped (0 if none).
int GuardUnderLock(char* e, const std::vector<Receiver>& receivers) {
    const std::uint32_t removal_id = g_removal_id.load();
    std::uint32_t n_entries = 0, n_slots = 0;
    const char* entries = nullptr;
    char* slots = nullptr;
    if (removal_id > 0xFFFF || !Read(e, kEntryCount, &n_entries) || !Read(e, kEntries, &entries) ||
        !Read(e, kSlotCount, &n_slots) || !Read(e, kSlots, &slots) || n_entries > 0x1000 || n_slots >= 0x4000)
        return -1;
    if (n_entries == 0 || n_slots == 0) return 0;  // no messages at all
    if (!entries || !slots) return -1;
    int wrapped = 0;
    for (std::uint32_t i = 0; i < n_entries; ++i) {
        std::uint16_t id = 0;
        std::uint32_t packed = 0;
        if (!Read(entries, i * 8, &id) || !Read(entries, i * 8 + 4, &packed)) return -1;
        if (id != removal_id) {
            MuteChildPartsUnderLock(entries, slots, n_slots, i, receivers);
            continue;
        }
        const std::uint32_t first_slot = packed & 0x3FFF, count = (packed >> 14) & 0x3FF;
        for (std::uint32_t k = first_slot; k < first_slot + count && k < n_slots; ++k) {
            char* slot = slots + std::size_t{k} * 16;
            std::uintptr_t receiver = 0;
            void* handler = nullptr;
            if (!Read(slot, 0, &receiver) || !Read(slot, 8, &handler)) return -1;
            receiver &= ~std::uintptr_t{1};
            if (!receiver || handler == reinterpret_cast<void*>(&GuardedRemoval) ||
                handler == reinterpret_cast<void*>(&Muted))
                continue;
            const char* name = "?";
            for (const Receiver& c : receivers)
                if (reinterpret_cast<std::uintptr_t>(c.object) == receiver) name = c.name;
            if (InList(name, kSkipOnChild, std::size(kSkipOnChild))) {
                *reinterpret_cast<void**>(slot + 8) = reinterpret_cast<void*>(&Muted);
                LOG("[mute]   removal of %s %p skipped (it would drop the player's own links)", name,
                    reinterpret_cast<void*>(receiver));
                continue;
            }
            if (!WrapRemoval(slot, reinterpret_cast<const void*>(receiver), handler)) {
                LOG("[mute] too many removal handlers to wrap");
                return -1;
            }
            ++wrapped;
            LOG("[mute]   removal of %s %p guarded", name, reinterpret_cast<void*>(receiver));
        }
    }
    return wrapped;
}

// ---- God mode (the overlay's testing switch; docs/re/hidden-features.md) ----
// The game's own GodMode (CheatDebugSettings +0x40) is a debug object the release never makes, and its IsGodMode
// script function is a stub (0xBCD20: xor al,al; ret). Ours: the local player's own damage handler, DSPlayerEntity.MsgDamage
// (0xDCD0E0; the life component has none [R]: up to a8ea113 it was looked for there and nothing was wrapped). It marks the
// message as dealt with (+8) when nothing may hurt you; with the switch on it always is. Entries are kept for every player
// entity wrapped (grow-only, newest first).
struct GodSlot {
    std::uintptr_t receiver;
    void* handler;
};
constexpr int kGodMax = 64;
GodSlot g_god[kGodMax];
std::atomic<int> g_god_count{0};
std::atomic<bool> g_god_on{false};
std::atomic<unsigned> g_god_dropped{0};
std::atomic<unsigned long long> g_hurt_ms{0};  // when the last logged damage reached you, 0: its result is logged

// #47, log only: what hurt you (chiral creatures and the rest). What it did to your life is logged by HurtTick.
void LogHurt(void* msg) {
    static std::atomic<int> s_lines{0};
    std::uint32_t m[40] = {};
    if (g_hurt_ms.load() || s_lines.load() >= 300 || !game::ReadMemory(msg, m, sizeof(m))) return;
    ++s_lines;
    char text[400] = "";
    int len = 0;
    for (const std::uint32_t w : m) len += std::snprintf(text + len, sizeof(text) - len, " %08X", w);
    LOG("[hurt] damage reaches you: message%s", text);
    g_hurt_ms = GetTickCount64();
}

void __fastcall GodHandler(void* receiver, void* msg) {
    const auto r = reinterpret_cast<std::uintptr_t>(receiver);
    for (int i = g_god_count.load(); i-- > 0;) {
        if (g_god[i].receiver != r) continue;
        LogHurt(msg);
        reinterpret_cast<void(__fastcall*)(void*, void*)>(g_god[i].handler)(receiver, msg);
        if (g_god_on.load(std::memory_order_relaxed)) static_cast<char*>(msg)[8] = 1, g_god_dropped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
}

int GodUnderLock(char* e, const std::vector<Receiver>& receivers) {
    std::uint32_t n_entries = 0, n_slots = 0;
    const char* entries = nullptr;
    char* slots = nullptr;
    if (!Read(e, kEntryCount, &n_entries) || !Read(e, kEntries, &entries) || !Read(e, kSlotCount, &n_slots) ||
        !Read(e, kSlots, &slots) || !entries || !slots || n_entries > 0x1000 || n_slots >= 0x4000)
        return -1;
    int wrapped = 0;
    for (std::uint32_t i = 0; i < n_entries; ++i) {
        std::uint16_t id = 0;
        std::uint32_t packed = 0;
        if (!Read(entries, i * 8, &id) || !Read(entries, i * 8 + 4, &packed)) return -1;
        const std::uint32_t first_slot = packed & 0x3FFF, count = (packed >> 14) & 0x3FF;
        for (std::uint32_t k = first_slot; k < first_slot + count && k < n_slots; ++k) {
            char* slot = slots + std::size_t{k} * 16;
            std::uintptr_t receiver = 0;
            void* handler = nullptr;
            if (!Read(slot, 0, &receiver) || !Read(slot, 8, &handler)) return -1;
            receiver &= ~std::uintptr_t{1};
            char msg[64] = "?";
            const Receiver& own = receivers.front();  // the entity itself
            if (receiver != reinterpret_cast<std::uintptr_t>(e) || !own.type || std::strcmp(own.name, "DSPlayerEntity") != 0 ||
                !MessageName(own, receiver, id, handler, msg, sizeof(msg)) || std::strcmp(msg, "MsgDamage") != 0)
                continue;
            const int at = g_god_count.load();
            if (at >= kGodMax) return wrapped;
            g_god[at] = {receiver, handler};
            g_god_count.store(at + 1);  // publishes the entry before the slot points at it
            *reinterpret_cast<void**>(slot + 8) = reinterpret_cast<void*>(&GodHandler);
            ++wrapped;
        }
    }
    return wrapped;
}

// ---- The copies' sounds beyond kSoundRange are dropped (issue #60, plan B of docs/re/three-player-bugs.md) ----
// Clearing the player bits of the copies' sound owner flags (plan A, sound_owner_flags) did not stop them being heard
// from far away (test 2026-12-12). So the handlers that start a copy's sounds are wrapped: past kSoundRange from your
// player the message is dropped. MsgAnimationEventEnds is never dropped (looping sounds still stop).
const char* const kSoundMessages[] = {
    "SoundComponent.MsgAnimationSoundEvent",          "SoundComponent.MsgAnimationEventStarts",
    "MorphemeSoundEventRemapComponent.MsgAnimationSoundEvent", "DSCustomSoundComponent.MsgAnimationSoundEvent",
    "DSCustomSoundComponent.MsgAnimationEventStarts", "GearMovementSoundComponent.MsgPlayGearSound",
    "DSPlayerFootstepImpactComponentRep.MsgAnimationTextEvent"};
constexpr int kSoundNames = static_cast<int>(std::size(kSoundMessages));
constexpr double kSoundRange = 40.0;
struct SoundSlot {
    std::uintptr_t receiver;
    void* handler;
    const char* entity;  // the copy: its position is +0xE8 (doubles)
    const void* player;  // or your player, for his own sounds and those of what he wears
};
constexpr int kSoundMax = 128;  // per message; grow-only (newest first), as the god-mode slots
SoundSlot g_sound[kSoundNames][kSoundMax];
std::atomic<int> g_sound_count[kSoundNames];
std::atomic<double> g_listener[3];
std::atomic<bool> g_listener_set{false};
std::atomic<const void*> g_silent[bodies::kSlots];
std::atomic<unsigned> g_silenced[kSoundNames];  // by message, your player's only
std::atomic<unsigned> g_sounds_dropped{0}, g_sounds_played{0};

template <int N>
void __fastcall SoundHandler(void* receiver, void* msg) {
    const auto r = reinterpret_cast<std::uintptr_t>(receiver);
    for (int i = g_sound_count[N].load(); i-- > 0;) {
        const SoundSlot& s = g_sound[N][i];
        if (s.receiver != r) continue;
        const void* const owner = s.player ? s.player : s.entity;
        for (const auto& silent : g_silent)
            if (silent.load(std::memory_order_relaxed) == owner) {
                if (s.player) g_silenced[N].fetch_add(1, std::memory_order_relaxed);
                return;
            }
        double p[3] = {};
        if (!s.player && g_listener_set.load(std::memory_order_relaxed) && Read(s.entity, 0xE8, &p)) {
            double d2 = 0;
            for (int k = 0; k < 3; ++k) {
                const double d = p[k] - g_listener[k].load(std::memory_order_relaxed);
                d2 += d * d;
            }
            if (d2 > kSoundRange * kSoundRange) {
                g_sounds_dropped.fetch_add(1, std::memory_order_relaxed);
                return;
            }
        }
        if (!s.player) g_sounds_played.fetch_add(1, std::memory_order_relaxed);
        reinterpret_cast<void(__fastcall*)(void*, void*)>(s.handler)(receiver, msg);
        return;
    }
}
void* const kSoundHandlers[] = {
    reinterpret_cast<void*>(&SoundHandler<0>), reinterpret_cast<void*>(&SoundHandler<1>),
    reinterpret_cast<void*>(&SoundHandler<2>), reinterpret_cast<void*>(&SoundHandler<3>),
    reinterpret_cast<void*>(&SoundHandler<4>), reinterpret_cast<void*>(&SoundHandler<5>),
    reinterpret_cast<void*>(&SoundHandler<6>)};
static_assert(std::size(kSoundHandlers) == kSoundNames);

int SoundUnderLock(char* e, const std::vector<Receiver>& receivers, const void* player = nullptr) {
    std::uint32_t n_entries = 0, n_slots = 0;
    const char* entries = nullptr;
    char* slots = nullptr;
    if (!Read(e, kEntryCount, &n_entries) || !Read(e, kEntries, &entries) || !Read(e, kSlotCount, &n_slots) ||
        !Read(e, kSlots, &slots) || !entries || !slots || n_entries > 0x1000 || n_slots >= 0x4000)
        return -1;
    int wrapped = 0;
    for (std::uint32_t i = 0; i < n_entries; ++i) {
        std::uint16_t id = 0;
        std::uint32_t packed = 0;
        if (!Read(entries, i * 8, &id) || !Read(entries, i * 8 + 4, &packed)) return -1;
        const std::uint32_t first_slot = packed & 0x3FFF, count = (packed >> 14) & 0x3FF;
        for (std::uint32_t k = first_slot; k < first_slot + count && k < n_slots; ++k) {
            char* slot = slots + std::size_t{k} * 16;
            std::uintptr_t receiver = 0;
            void* handler = nullptr;
            if (!Read(slot, 0, &receiver) || !Read(slot, 8, &handler)) return -1;
            receiver &= ~std::uintptr_t{1};
            if (!receiver || handler == reinterpret_cast<void*>(&Muted)) continue;
            for (const Receiver& c : receivers) {
                char msg[64] = "?", full[136];
                if (!c.type || !MessageName(c, receiver, id, handler, msg, sizeof(msg))) continue;
                std::snprintf(full, sizeof(full), "%s.%s", c.name, msg);
                int n = 0;
                while (n < kSoundNames && std::strcmp(full, kSoundMessages[n]) != 0) ++n;
                if (n < kSoundNames) {
                    if (const int at = g_sound_count[n].load(); at < kSoundMax) {
                        g_sound[n][at] = {receiver, handler, e, player};
                        g_sound_count[n].store(at + 1);  // publishes the entry before the slot points at it
                        *reinterpret_cast<void**>(slot + 8) = kSoundHandlers[n];
                        ++wrapped;
                        if (player) LOG("[sound] your %s wrapped on %p", full, e);
                        else LOG("[sound] %s wrapped on body %p: dropped beyond %.0f m", full, e, kSoundRange);
                    }
                }
                break;
            }
        }
    }
    return wrapped;
}

// The entity and its parts as message receivers, then MuteUnderLock (or GuardUnderLock) under its message lock.
int UnderLock(void* entity, bool first, bool mute, bool god = false, const void* player = nullptr) {
    char* e = static_cast<char*>(entity);
    std::uint32_t n_components = 0;
    void* const* components = nullptr;
    if (!e || !Read(e, kComponentCount, &n_components) || !Read(e, kComponents, &components) || n_components > 512 ||
        (n_components && !components))
        return -1;
    std::vector<Receiver> receivers;
    const auto add = [&](const void* object) {
        Receiver r{object, DecimaType(object), "?", false};
        if (r.type && !TypeName(r.type, r.name, sizeof(r.name))) r.type = nullptr;
        r.keep = r.type && InList(r.name, kKeep, std::size(kKeep));
        receivers.push_back(r);
    };
    void* rep = nullptr;  // the entity's replication object: its own table at +0x210, not muted (logged to see)
    Read(e, 0x70, &rep);
    if (first && mute) LOG("[mute] body %p, replication object %p", e, rep);
    add(e);  // the entity's own handlers (DSPlayerEntity: its update also runs the global player clock)
    for (std::uint32_t i = 0; i < n_components; ++i) {
        void* c = nullptr;
        if (!Read(components, i * 8, &c)) return -1;
        if (c) add(c);
    }
    auto* lock = reinterpret_cast<CRITICAL_SECTION*>(e + kLock);
    EnterCriticalSection(lock);  // only reads and slot writes inside: no engine code runs while it is held
    const int n = player ? SoundUnderLock(e, receivers, player) : god ? GodUnderLock(e, receivers) : mute ? MuteUnderLock(e, receivers, first) : GuardUnderLock(e, receivers);
    if (mute && n >= 0) SoundUnderLock(e, receivers);  // a slot already ours no longer names its message: skipped
    LeaveCriticalSection(lock);
    return n;
}
}  // namespace

int MuteBodyLogic(void* entity, bool first) { return UnderLock(entity, first, true); }

int GuardRemoval(void* entity) { return UnderLock(entity, false, false); }

int WrapPlayerDamage(void* entity) { return UnderLock(entity, false, false, true); }
void SetGodMode(bool on) { g_god_on.store(on); }
bool GodMode() { return g_god_on.load(); }

void HurtTick(void* player, unsigned long long now) {
    constexpr std::size_t kFrom = 0x40, kWords = 0x60;
    static float s_before[kWords] = {};
    static bool s_have = false;
    const auto hurt = g_hurt_ms.load();
    if (hurt && now < hurt + 300) return;  // the numbers from before the hit are kept
    float life[kWords] = {};
    const char* comp = static_cast<const char*>(FindComponent(player, "DSPlayerLifeComponent"));
    const bool have = comp && game::ReadMemory(comp + kFrom, life, sizeof(life));
    if (hurt) {
        char text[400] = "";
        int len = 0;
        for (std::size_t i = 0; have && s_have && i < kWords && len < 340; ++i)
            if (s_before[i] != life[i] && std::isfinite(s_before[i]) && std::isfinite(life[i]) && std::fabs(life[i]) > 1e-6f && std::fabs(life[i]) < 1e7f)
                len += std::snprintf(text + len, sizeof(text) - len, " +%zX %.2f -> %.2f", kFrom + i * 4, s_before[i], life[i]);
        LOG("[hurt]   your life component 0.3 s later:%s", len ? text : " nothing changed");
        g_hurt_ms = 0;
    }
    std::memcpy(s_before, life, sizeof(life));
    s_have = have;
}
void WrapPlayerSounds(void* player, void* worn) {
    for (void* root : {player, worn}) {
        if (!root) continue;
        UnderLock(root, false, false, false, player);
        for (void* child : ChildEntities(root)) UnderLock(child, false, false, false, player);
    }
}
namespace {
// Where the game puts its sound objects while you are silent. Written and read without a lock: a torn entry costs one sound.
struct Placed {
    std::atomic<std::uint64_t> object{0};
    std::atomic<double> x{0}, y{0}, z{0};
    std::atomic<std::uint64_t> placed{0};
};
Placed g_placed[4096];
Placed& PlacedOf(std::uint64_t object) { return g_placed[(object * 0x9E3779B97F4A7C15ull) >> 52]; }
std::mutex g_events_lock;
std::map<std::uint32_t, int> g_events[2];  // the events the game started while you were silent: at your place (dropped), elsewhere

using PlaceFn = int(__cdecl*)(std::uint64_t object, const void* transform, int flags);
PlaceFn g_place = nullptr;
int __cdecl PlaceDetour(std::uint64_t object, const void* transform, int flags) {
    if ((hazards::Listening() || g_silent[0].load(std::memory_order_relaxed)) && transform) {
        double at[3];  // Wwise's: two vectors of floats, then x, z, y
        std::memcpy(at, static_cast<const char*>(transform) + 24, sizeof(at));
        Placed& p = PlacedOf(object);
        p.placed.store(0);
        p.object.store(object), p.x.store(at[0]), p.y.store(at[2]);
        p.z.store(at[1]);
        p.placed.store(GetTickCount64());
    }
    return g_place(object, transform, flags);
}

using PostFn = unsigned(__cdecl*)(unsigned event, std::uint64_t object, unsigned flags, void* callback, void* cookie, unsigned externals,
                                  void* external, unsigned playing);
PostFn g_post = nullptr;
struct Posted {
    unsigned playing = 0, event = 0;
    std::uint64_t object = 0;
};
Posted g_posted[2048];  // the numbers count up: a sound stays here for the next 2047
std::mutex g_posted_lock;
unsigned __cdecl PostDetour(unsigned event, std::uint64_t object, unsigned flags, void* callback, void* cookie, unsigned externals,
                            void* external, unsigned playing) {
    if (const void* me = g_silent[0].load(std::memory_order_relaxed)) {
        const Placed& p = PlacedOf(object);
        double at[2] = {};
        // At any depth: the character is far below you then.
        const bool here = p.object.load() == object && Read(me, 0xE8, &at) && std::hypot(p.x.load() - at[0], p.y.load() - at[1]) < 1.5;
        {
            std::lock_guard<std::mutex> l(g_events_lock);
            ++g_events[here ? 0 : 1][event];
        }
        if (here) return 0;  // not playing
    }
    const unsigned made = g_post(event, object, flags, callback, cookie, externals, external, playing);
    if (made && hazards::Listening() && hazards::Event(event)) {
        const auto& p=PlacedOf(object);
        auto stamp=p.placed.load();
        const hazards::Point xyz{p.x.load(),p.y.load(),p.z.load()};
        if (p.object.load()!=object || stamp!=p.placed.load()) stamp=0;
        hazards::Heard(event,object,xyz,stamp);
    }
    if (made) {
        std::lock_guard<std::mutex> l(g_posted_lock);
        g_posted[made % std::size(g_posted)] = {made, event, object};
    }
    return made;
}
}  // namespace
void InstallSoundWatch() {
    const auto exported = [](const char* name) { return reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(nullptr), name)); };
    void* const post = exported("?PostEvent@SoundEngine@AK@@YAII_KIP6AXW4AkCallbackType@@PEAUAkCallbackInfo@@@ZPEAXIPEAUAkExternalSourceInfo@@I@Z");
    void* const place = exported("?SetPosition@SoundEngine@AK@@YA?AW4AKRESULT@@_KAEBVAkWorldTransform@@W4AkSetPositionFlags@@@Z");
    const bool ok = post && place && hooks::Create("sound_place", reinterpret_cast<PlaceFn>(place), &PlaceDetour, &g_place) &&
                    hooks::Create("sound_post", reinterpret_cast<PostFn>(post), &PostDetour, &g_post);
    LOG("[sound] other sounds at your place under the ground: %s", ok ? "silenced" : "NOT silenced");
}
bool PostedAs(unsigned playing, unsigned* event, std::uint64_t* object) {
    std::lock_guard<std::mutex> l(g_posted_lock);
    const Posted& p = g_posted[playing % std::size(g_posted)];
    if (!playing || p.playing != playing) return false;
    *event = p.event, *object = p.object;
    return true;
}
void SilenceSounds(int slot, const void* entity) {
    if (!bodies::ValidSlot(slot) && slot != 0) return;
    if (g_silent[slot].exchange(entity) == entity || entity || slot) return;
    std::string text;
    for (int n = 0; n < kSoundNames; ++n)
        if (const unsigned count = g_silenced[n].exchange(0)) text += "  " + std::to_string(count) + " " + kSoundMessages[n];
    LOG("[sound] under the ground, of yours kept silent:%s", text.empty() ? " none" : text.c_str());
    std::map<std::uint32_t, int> events[2];
    {
        std::lock_guard<std::mutex> l(g_events_lock);
        for (int k = 0; k < 2; ++k) events[k].swap(g_events[k]);
    }
    for (int k = 0; k < 2; ++k) {
        text.clear();
        for (const auto& [id, n] : events[k]) {
            char one[32];
            std::snprintf(one, sizeof(one), " %08X x%d", id, n);
            if (text.size() < 1500) text += one;
        }
        LOG("[sound] under the ground, %s: %zu events:%s", k ? "played, elsewhere" : "silenced at your place", events[k].size(), text.c_str());
    }
}
void SetSoundListener(const double pos[3]) {
    for (int k = 0; k < 3; ++k) g_listener[k].store(pos[k], std::memory_order_relaxed);
    g_listener_set.store(true, std::memory_order_relaxed);
}
unsigned SoundsDropped() { return g_sounds_dropped.load(); }
unsigned SoundsPlayed() { return g_sounds_played.load(); }
unsigned GodModeDropped() { return g_god_dropped.load(); }

void SeatBody(int slot, void* vehicle, void* local, const net::Seat& seat) {
    if (!bodies::ValidSlot(slot)) return;
    Seated& s = g_seated[slot];
    AcquireSRWLockExclusive(&s.lock);
    s.vehicle = vehicle, s.local = local, s.seat = seat;
    ReleaseSRWLockExclusive(&s.lock);
}

bool SeatPlace(int slot, WorldTransform* at) {
    if (!bodies::ValidSlot(slot)) return false;
    Seated& s = g_seated[slot];
    AcquireSRWLockShared(&s.lock);
    void *const vehicle = s.vehicle, *const local = s.local;
    net::Seat seat = s.seat;
    ReleaseSRWLockShared(&s.lock);
    WorldTransform v{};
    if (!vehicle) return false;
    std::array<float, 3> sway{};
    if (passenger::Sits(local, &v, &sway) == vehicle)
        for (int k = 0; k < 3; ++k) seat.at[k] += sway[k];
    else if (!GetWorldTransform(vehicle, &v)) return false;
    else seat.at[2] += vehicleprobe::CabinUp(vehicle);
    passenger::FromTruck(v.pos, v.rot, seat, at->pos, at->rot);
    return true;
}

unsigned long long BodyModelUpdates(int slot) {
    return bodies::ValidSlot(slot) ? g_model_updates[slot].load(std::memory_order_relaxed) : 0;
}

}  // namespace ds2coop::game
