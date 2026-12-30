#pragma once
// Several partner bodies in one game (docs/three-player.md, "Bodies"): the rules every body helper shares, as plain
// logic with no game code, so the tests can check them. A body lives in a slot 1..kMaxBodies; the local player is
// not a slot. Each other player of the session has the body in their slot (SlotOfPlayer); slot 1 is the partner of
// the two-player mod. A slot with no player can hold an F8 stand-in for tests.
#include <iterator>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace ds2coop::bodies {

inline constexpr int kMaxBodies = 3;
inline constexpr int kSlots = kMaxBodies + 1;  // arrays indexed by slot; [0]: none, or not known
inline constexpr bool ValidSlot(int slot) { return slot >= 1 && slot <= kMaxBodies; }

// The private room owns its own companions. Outside, honor the sender's visibility bits.
inline constexpr std::uint32_t kCompanions = (1u << 2) | (1u << 3) | (1u << 9);  // pod, BB, Dollman
inline constexpr std::uint32_t EquipmentMask(bool room) {
    constexpr std::uint32_t basic = (1u << 4) | (1u << 11) | (1u << 12);
    return room ? basic : basic | kCompanions;
}

// The private-room copy can lose the attachment while the glasses mesh stays visible.
inline constexpr std::uint32_t PartnerAppearance(std::uint32_t shown, bool room) {
    return room ? shown & ~(1u << 12) : shown;
}

// Whether a body is out of sight, with everything on it: your cutscene, or its player's. Not a private-room action of theirs
// (shower, drink, sit), which the game plays as a scene too: the body stays in the room.
inline constexpr bool BodyHidden(bool my_scene, bool their_scene, bool in_room) { return my_scene || (their_scene && !in_room); }
// Whether a body wears its player's character. In the private room it is Sam in the room clothes: with a character on, a room
// action hid both (the character for the scene, Sam under it) and left the glasses in the air (public #16).
inline constexpr bool CharacterOn(bool worn, bool in_room) { return worn && !in_room; }

// ---- Baggage node ids ----
// A body's baggage node gets bit 31 on its id and parent id so it links only with that body's nodes (real ids never
// have it, docs: tenth test). With two bodies made from one resource, bit 31 alone links body A's node under body B's
// (the freed-node crash of the eleventh test). Each body's tag also flips bits 29-30 by (slot - 1): XOR, not OR,
// because real ids DO use bits 29-30 (the eleventh test's 6565A4FF and 669C97FD have both set), so an ORed index
// would give every body the same id. XOR keeps each body's ids distinct from each other (one-to-one per slot), slot
// 1's tag stays exactly the two-player one (id | 0x80000000), and two bodies' nodes only meet if the resource has two
// ids that differ in just bits 29-30 (checked and logged at runtime, baggage.cpp).
inline constexpr std::uint32_t kBodyIdBit = 0x80000000u;
inline constexpr std::uint32_t kBodyIndexBits = 0x60000000u;

inline constexpr std::uint32_t BodyIdFlip(int slot) { return (static_cast<std::uint32_t>(slot - 1) & 3u) << 29; }
// 0 stays 0 (no id / no parent).
inline constexpr std::uint32_t TagBodyId(std::uint32_t id, int slot) {
    return id ? ((id & ~kBodyIdBit) ^ BodyIdFlip(slot)) | kBodyIdBit : 0u;
}
inline constexpr bool IsBodyId(std::uint32_t id) { return (id & kBodyIdBit) != 0; }
// The real id a body's tagged id came from (its slot is needed: the id alone does not say which body).
inline constexpr std::uint32_t UntaggedId(std::uint32_t tagged, int slot) {
    return tagged ? (tagged & ~kBodyIdBit) ^ BodyIdFlip(slot) : 0u;
}
// A real id that uses bits 29-30 (normal, the eleventh test's do): logged, to learn the id layout.
inline constexpr bool IdUsesIndexBits(std::uint32_t real_id) { return (real_id & kBodyIndexBits) != 0; }

// ---- Where the bodies stand ----
// One push of a drawn body away from one other character (you, or a body placed before it this frame): nothing when
// they are kRoom or more apart (or more than 1.5 m apart in height); closer, the push that puts it at `room`; on one
// spot (under 0.15 m) along `side` (a unit vector on the ground). The two-player MakeRoom, as a function.
// `d` (dx, dy, dz): the body minus the other. True when it pushes (out set).
inline bool RoomPush(const double d[3], double room, const double side[2], double out[2]) {
    out[0] = out[1] = 0;
    const double dist = std::sqrt(d[0] * d[0] + d[1] * d[1]);
    if (dist >= room || std::fabs(d[2]) >= 1.5) return false;
    if (dist < 0.15) {
        out[0] = side[0] * room - d[0], out[1] = side[1] * room - d[1];
    } else {
        const double ux = d[0] / dist, uy = d[1] / dist;
        out[0] = ux * (room - dist), out[1] = uy * (room - dist);
    }
    return true;
}

// Which way a body goes when it lands on your spot, as a multiple of your right: the two-player rule for slot 1 (the
// guest's body to the host's left, the host's body to the guest's right), slot 2 the other side, slot 3 the first
// side again (it is then pushed off slot 1's body, so it ends further out).
inline constexpr double SameSpotSide(int slot, bool host) {
    const double first = host ? -1.0 : 1.0;
    return slot == 2 ? -first : first;
}

// A guest arrives where the host stands: whether it does, and how far to the host's right each guest (1 to 3) goes.
template <class A, class B>
bool SameSpot(const A& a, const B& b) {
    const double d[3] = {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
    return d[0] * d[0] + d[1] * d[1] + d[2] * d[2] < 1.0;
}
// After a load that put all on one spot (out of the first base, 2026-12-30): looked for until the guest walks off by itself, 15 s at most.
inline constexpr bool StillLanding(double moved_m, unsigned long long since_load_ms) { return moved_m < 1.0 && since_load_ms < 15000; }
inline constexpr double JoinSide(int guest) { return guest == 2 ? -1.5 : guest == 3 ? 3.0 : 1.5; }

// F10 / the stand-ins: a body that follows your own pose shows it this long ago and this far to your right (negative:
// left). Slot 1 keeps the two-player 1.5 s, 2 m right; the others stand apart and lag a little more, so three bodies
// following you do not stack.
inline constexpr unsigned long long FollowDelayMs(int slot) { return slot == 2 ? 2000 : slot == 3 ? 2500 : 1500; }
inline constexpr double FollowSide(int slot) { return slot == 2 ? -2.0 : slot == 3 ? 4.0 : 2.0; }
inline constexpr unsigned long long kMaxFollowDelayMs = 2500;

// A stand-in that mirrors the partner (F8 while a partner is connected): their pose, this far to their right.
inline constexpr double PartnerMirrorSide(int slot) { return slot == 2 ? -1.5 : slot == 3 ? 1.5 : 0.0; }

// ---- Suit colours ----
// Each player has a colour for the suit's normal light: player 1 (the host) the game's blue, player 2 purple, player
// 3 amber; player 4 teal exists only for the one-PC tests (three stand-ins on the host). A body shows another player:
// the slots go through the other player numbers in order (the host's slots: players 2, 3, 4; a guest's (player 2):
// 1, 3, 4). Slot 1 is then exactly the two-player colour (purple on the host's screen, blue on the guest's).
enum class SuitColour : std::uint8_t { blue = 0, purple = 1, amber = 2, teal = 3, green = 4, red = 5, pink = 6, yellow = 7, lime = 8, white = 9 };
inline constexpr const char* kSuitColourNames[] = {"Blue", "Purple", "Amber", "Teal", "Green", "Red", "Pink", "Yellow", "Lime", "White"};
inline constexpr const char* SuitColourName(SuitColour c) { return kSuitColourNames[static_cast<int>(c)]; }
inline constexpr int PlayerOfSlot(int slot, int my_player) {
    int p = 0;
    for (int seen = 0; seen < slot;)
        if (++p != my_player) ++seen;
    return p;
}
// The body slot that shows player `player` in the game of player `my_player` (PlayerOfSlot's inverse; 1-based player
// numbers, the session's player number + 1): 0 for yourself or a player out of range. The host's game: guest N in
// slot N; a guest's: the host in slot 1, then the other guests in order (docs/three-player.md, "Network").
inline constexpr int SlotOfPlayer(int player, int my_player) {
    if (player < 1 || player > kMaxBodies + 1 || player == my_player) return 0;
    return player < my_player ? player : player - 1;
}
inline constexpr SuitColour ColourOfPlayer(int player) {
    return player == 2 ? SuitColour::purple : player == 3 ? SuitColour::amber : player == 4 ? SuitColour::teal
                                                                                            : SuitColour::blue;
}
// A player's picked colour (the Settings tab, the owner 2026-12-23; sent in the gear message): 0 = by player number as
// above, 1..kSuitColourChoices = SuitColour(choice - 1).
inline constexpr std::uint8_t kSuitColourChoices = static_cast<std::uint8_t>(std::size(kSuitColourNames));
inline constexpr SuitColour PickedColour(std::uint8_t choice, int player) {
    return choice >= 1 && choice <= kSuitColourChoices ? static_cast<SuitColour>(choice - 1) : ColourOfPlayer(player);
}
// The colour as a tint of the game's blue at its brightness `level`: rgb.
inline void TintRgb(SuitColour c, float level, float out[3]) {
    switch (c) {
        case SuitColour::purple: out[0] = 0.6f * level, out[1] = 0.15f * level, out[2] = level; break;
        case SuitColour::amber: out[0] = level, out[1] = 0.72f * level, out[2] = 0.05f * level; break;  // 0.45 looked red
        case SuitColour::teal: out[0] = 0.05f * level, out[1] = 0.9f * level, out[2] = 0.7f * level; break;
        case SuitColour::green: out[0] = 0.05f * level, out[1] = level, out[2] = 0.15f * level; break;
        case SuitColour::red: out[0] = level, out[1] = 0.03f * level, out[2] = 0.03f * level; break;
        case SuitColour::pink: out[0] = level, out[1] = 0.15f * level, out[2] = 0.55f * level; break;
        case SuitColour::yellow: out[0] = level, out[1] = 0.95f * level, out[2] = 0.05f * level; break;
        case SuitColour::lime: out[0] = 0.5f * level, out[1] = level, out[2] = 0.05f * level; break;
        case SuitColour::white: out[0] = out[1] = out[2] = level; break;
        default: out[0] = out[1] = out[2] = -1; break;  // blue: the game's own (not a tint)
    }
}

// ---- One create per frame ----
// Making a body is the heaviest thing the mod does in a frame (its create, mute, dress, baggage logs): never two in
// one frame. Game thread.
class CreateGate {
public:
    // True once per frame number: the caller may make a body now.
    bool Take(std::uint64_t frame) {
        if (frame == last_) return false;
        last_ = frame;
        return true;
    }
    // True if a body was already made in this frame (Take would refuse).
    bool Peek(std::uint64_t frame) const { return frame == last_; }

private:
    std::uint64_t last_ = ~0ull;
};

// ---- A small lock-free table: which entity each slot has ----
// Written on the game thread, read from job threads (the trigger query, the model update): plain atomics, no lock,
// no allocation. Index 0 is unused.
class EntityTable {
public:
    void Set(int slot, void* entity) {
        if (!ValidSlot(slot)) return;
        // One entity in one slot only: a new body can get the address of one just removed from another slot.
        if (entity)
            for (int s = 1; s <= kMaxBodies; ++s)
                if (s != slot && at_[s].load(std::memory_order_relaxed) == entity) at_[s].store(nullptr);
        at_[slot].store(entity, std::memory_order_release);
    }
    void* Get(int slot) const { return ValidSlot(slot) ? at_[slot].load(std::memory_order_acquire) : nullptr; }
    // The slot holding `entity`, or 0.
    int SlotOf(const void* entity) const {
        if (!entity) return 0;
        for (int s = 1; s <= kMaxBodies; ++s)
            if (at_[s].load(std::memory_order_relaxed) == entity) return s;
        return 0;
    }
    int Count() const {
        int n = 0;
        for (int s = 1; s <= kMaxBodies; ++s) n += at_[s].load(std::memory_order_relaxed) ? 1 : 0;
        return n;
    }

private:
    std::atomic<void*> at_[kSlots] = {};
};

// ---- Slot choice ----
// F8: the lowest free slot (slot 1 first: the partner's, as the two-player F8; then the stand-ins 2, 3). 0: none.
// `used` bit s: slot s has a body, or one still being removed.
inline constexpr int FirstFreeSlot(unsigned used) {
    for (int s = 1; s <= kMaxBodies; ++s)
        if (!(used >> s & 1u)) return s;
    return 0;
}
// F9: the newest body (made last). `made_order[s]`: a counter given at its create, 0 for no body. 0: none.
inline int NewestSlot(const std::uint64_t made_order[kSlots]) {
    int best = 0;
    for (int s = 1; s <= kMaxBodies; ++s)
        if (made_order[s] && (!best || made_order[s] > made_order[best])) best = s;
    return best;
}

// ---- Go to a partner (the co-op window) ----
// Players by the session's number: 0 the host, 1..3 the guests (kPlayers of them). The co-op window's target is
// kGoNearest (the nearest other player who has a character) or one player's number.
inline constexpr int kPlayers = kMaxBodies + 1;
inline constexpr int kGoNearest = -1;
// The body slot to go to. `player[slot]`: the session's player number each slot shows (-1 none); `ready[slot]`: that
// player is connected and has a character (and is not in a cutscene); `dist2[slot]`: squared distance from you (only
// read for kGoNearest). A named player: their slot, ready or not (the caller logs why not now); 0 if no slot shows
// them. Nearest: the closest ready slot (the lower slot on a tie); none ready: the lowest slot with a player (for the
// "not now" log), else 0.
inline int ChooseGoToSlot(int want, const int player[kSlots], const bool ready[kSlots], const double dist2[kSlots]) {
    if (want != kGoNearest) {
        for (int s = 1; s <= kMaxBodies; ++s)
            if (player[s] >= 0 && player[s] == want) return s;
        return 0;
    }
    int best = 0;
    for (int s = 1; s <= kMaxBodies; ++s)
        if (ready[s] && player[s] >= 0 && (!best || dist2[s] < dist2[best])) best = s;
    if (best) return best;
    for (int s = 1; s <= kMaxBodies; ++s)
        if (player[s] >= 0) return s;
    return 0;
}
// The co-op window's target button: the next one after `current` in the order nearest, the host, guest 1, 2, 3,
// skipping yourself (`me`, -1 not known) and players not connected (`connected[player]`). Back to nearest at the end.
inline int NextGoTarget(int current, const bool connected[kPlayers], int me) {
    for (int p = current + 1; p < kPlayers; ++p)
        if (p != me && connected[p]) return p;
    return kGoNearest;
}
// A target that is no longer there (they left) falls back to nearest.
inline int ValidGoTarget(int target, const bool connected[kPlayers], int me) {
    return target >= 0 && target < kPlayers && target != me && connected[target] ? target : kGoNearest;
}

// During creation a partner is not yet registered. Never suppress a local or ambiguous rebuild.
inline bool SkipWheelBuild(bool partner, const void* owner, const void* inventory,
                           const void* local, const void* local_inventory) {
    return partner && owner && inventory && local && local_inventory &&
           owner != local && inventory != local_inventory;
}

}  // namespace ds2coop::bodies
