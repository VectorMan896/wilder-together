#pragma once
// Walk / run animation for the partner's body (docs, "Creating an entity", eighteenth test).
// A player's locomotion animation is motion matching: the kept DSPlayerApplyMotionMatchingComponent (0xF794C0) and
// DSPlayerState (0xE04C50 -> 0xF7A250) build the trajectory from the mover's velocity, DSPlayerMover vfunc +0xD0
// (0xEBC600). On the body the mover and controller are muted, so its velocity is always 0 and it stands idle while
// it is placed around. This hook gives the body's mover (only it) the velocity of its placed poses.

#include <array>
#include <cstdint>
#include <vector>

#include "mod/melee_rules.hpp"
#include "mod/wind_rules.hpp"
#include "net/pulses.hpp"

namespace ds2coop::game {

// A player's animation-graph inputs (AnimationManager variables of type 0 bool, 1 int, 2 float, 3 vec4; same order on every
// player entity: one resource). What the muted controller and state write each frame (Speed, Move_Float, the
// motion-matching trajectory, headings, ...): the body's graph stays in "stand" without them (docs, nineteenth test).
struct AnimVars {
    std::vector<std::array<float, 4>> values;  // raw 16 bytes per variable (an int is its first 4 bytes)
    std::vector<std::uint8_t> types;           // 0..3 each (4+: unknown, never sent or set)
    std::uint32_t hash = 0;                    // of the names and types: the same table on both PCs
};

// Start-up thread, after Resolve and hooks::Init. False (logged) if the address is missing: the body then stays idle.
bool InstallBodyMotion();

// Game thread, every frame while it lasts (it ends by itself 0.2 s after the last call): the local player's own steps, `rate` times
// as long. The game still sweeps them against walls and slopes.
void Hurry(void* local, double rate);
// What the steps were since the last call, before they were made longer, and the fastest speed the animation was told.
struct Steps {
    double metres = 0, seconds = 0, told = 0;
};
Steps TakeSteps();

// Game thread. Body `slot`'s mover ([body+0xC0], a DSPlayerMover), or null before the body is removed. Each slot
// (1..3, docs/three-player.md) has its own velocity, smoother and animation state; a new body resets its slot's.
void SetBodyMover(int slot, void* body);

// Game thread, every frame while the body lives: `pos` is where it was placed this frame, or null if it was not
// (then the velocity falls to 0). Teleports (over 30 m/s) reset it.
void TrackBodyMotion(int slot, const double* pos);

// Game thread (F6, while the body lives): why it does or does not walk. Logs for the body and the local player the
// motion-matching gate (0xDB3470(e, 0xC0): the trajectory step 0xF7A250 runs only when true; a query, called guarded),
// the mover's velocity reads the hook served for the body, and every AnimationManager variable ([e+0x8A8]: +0x50
// count, +0x58 entries of 0x40: +0 name, +8 graph id, +0xD type 1 int / 2 float / 3 vec4, +0x20 value) whose value
// differs between the two.
void LogBodyAnimation(void* body, void* local);

// Game thread. Copies the entity's variables, with their types and the table hash (read once per table, cached),
// false if it has no AnimationManager.
bool ReadAnimVars(void* entity, AnimVars* out);
// Game thread, while the body lives: gives the body these values, under its entity lock, the way the engine sets
// them (value at entry+0x20, then AnimationManager vfunc +0x170 bool (u8) / +0x168 int / +0x160 float / +0x158 vec4
// when bound; bool from 0x21F4B0). Only the changed ones. Not the ones a pulse holds (FirePulse .. EndPulse).
void ApplyAnimVars(void* body, const AnimVars& vars);

// Game thread, every frame while the body follows the local player (F10, a test on one PC): the local player's child
// entities that have their own GraphAnimationManager (the Odradek arm?) give their variables, as they are now, to the
// body's child made from the same resource (in order). An experiment: no delay, nothing sent to a partner yet.
// Logs once per body what was paired.
void CopyChildAnims(void* body, void* local);

// Animation pulses (docs/re/partner-actions-spec.md (5)): the one-frame bool requests behind the partner's one-shot
// actions (pick-ups, eating, gestures).
//
// Step B of the sender. Start-up thread, after Resolve and hooks::Init: a hook on DSPlayerState's request flush
// (anim_flush 0xDFC430, a job thread) notes each bool record whose pulse request the flush carried out, for the local
// player's entity only. False (logged) if the address is missing: the pulses then come from the tick sampler alone.
bool InstallPulseCapture();
// Game thread, every tick: the local player's entity (null when there is none: a load). The hook compares against it.
void SetPulseEntity(void* local);
// Game thread: ORs the pulses the flush carried out since the last call into *out; returns how many indices.
unsigned TakeFlushPulses(net::PulseSet* out);
// Any thread: the flush hook's calls for the local entity and the time spent in its own work (microseconds) since
// the last call, and whether it stopped after a fault.
void TakeFlushCost(std::uint64_t* calls, double* us, bool* off);

// Any thread: the name of variable `index` of the table with this hash (as ReadAnimVars saw it), or "?".
void AnimVarName(std::uint32_t hash, std::uint32_t index, char* out, std::size_t n);

// Receiver, game thread, while the body lives: sets bool variable `index` of the body to 1 the way ApplyAnimVars
// does, and keeps ApplyAnimVars off it until EndPulse. False if it is not a bool or on a fault (then the variables
// stop for this session, as in ApplyAnimVars).
bool FirePulse(void* body, std::uint32_t index);
// Sets it back to `value` (the playback's snapshot value, normally 0) and lets ApplyAnimVars have it again.
bool EndPulse(void* body, std::uint32_t index, std::uint8_t value);
// Forgets every held index of body `slot` (the body is gone, or hidden after EndPulse calls).
void ForgetPulses(int slot);

// The tags a pick-up raises on a player's graph (spec (6.5)), as slots of DSPlayerEntity's tag id table
// (entity+0x378): "Pickup" (+0x34), "Baggage_Pickup" (+0x38C), "PickupUpper_Pass" (+0x3A8).
inline constexpr std::uint32_t kPickupTagSlots[3] = {0x34 / 4, 0x38C / 4, 0x3A8 / 4};
inline constexpr const char* kPickupTagNames[3] = {"Pickup", "Baggage_Pickup", "PickupUpper_Pass"};
// Game thread: for kWatchMs after Start, logs when each pick-up tag of `entity` turns on or off (anim_tag_active,
// the query F6 already uses; guarded). `who` names it in the log.
class TagWatch {
public:
    static constexpr unsigned long long kWatchMs = 2000;
    void Start(unsigned long long now) { until_ = now + kWatchMs, since_ = now, first_ = true, seen_ = 0; }
    void Tick(const char* who, void* entity, unsigned long long now);
    void Stop() { until_ = 0; }
    bool Active() const { return until_ != 0; }

private:
    unsigned long long until_ = 0, since_ = 0;
    int last_[3] = {};
    int seen_ = 0;  // bit k: tag k was on during this watch
    bool first_ = false;
    bool ids_logged_ = false;
};

// Whether a character plays a melee move (public #29, docs/re/melee.md; log only): from each start on, for kWatchMs or
// until the next, the melee tags its own graph raises. One line per move. Game thread. `pulsed`: the starting pulse
// fired this frame (`vars` may hold it too).
class MeleeWatch {
public:
    static constexpr unsigned long long kWatchMs = 1500;
    void Tick(const char* who, void* entity, const AnimVars& vars, bool pulsed, unsigned long long now);

private:
    void Report(const char* who, unsigned long long now);
    melee::Starts starts_;
    float kind_ = 0, variant_ = 0;
    unsigned long long since_ = 0;  // 0: no move watched
    unsigned long long first_ms_ = 0;
    std::uint32_t seen_ = 0;  // bit k: melee::kTags[k] was on
};

// Whether a character leans into strong wind (public #28, docs/re/wind-and-mask.md; log only): its values ask for the pose,
// its own graph says whether an upper body pose plays. One line per stretch of wind. Game thread. True when a body passed.
class WindWatch {
public:
    bool Tick(const char* who, void* entity, const AnimVars& vars, unsigned long long now);

private:
    wind::Gust gust_;
};

}  // namespace ds2coop::game
