#include "mod/puppet.hpp"
#include "mod/places.hpp"

#include <atomic>
#include <cmath>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include "mod/baggage.hpp"
#include "mod/castload.hpp"
#include "mod/backpack.hpp"
#include "mod/backpack_rules.hpp"
#include "mod/bodies_logic.hpp"
#include "mod/dirt.hpp"
#include "mod/cargo.hpp"
#include "mod/creatures.hpp"
#include "mod/grabhunters.hpp"
#include "mod/floor.hpp"
#include "mod/footprints.hpp"
#include "mod/feed.hpp"
#include "mod/game.hpp"
#include "mod/teleport.hpp"
#include "mod/gearlights.hpp"
#include "mod/log.hpp"
#include "mod/mute.hpp"
#include "mod/orders.hpp"
#include "mod/edition.hpp"
#include "mod/motion.hpp"
#include "mod/outfit.hpp"
#include "mod/solid.hpp"
#include "mod/solo_area.hpp"
#include "mod/mirror.hpp"
#include "mod/probe.hpp"
#include "mod/saves.hpp"
#include "mod/selfcheck.hpp"
#include "mod/session.hpp"
#include "mod/vehicleprobe.hpp"
#include "mod/visit.hpp"
#include "mod/weapons.hpp"
#include "net/interp.hpp"
#include "net/pulses.hpp"

namespace ds2coop::puppet {


namespace {

using bodies::kMaxBodies;

// ---- One partner body (docs/three-player.md, "Bodies") ----
// Up to kMaxBodies bodies, each in a slot 1..3 with all its state here. Slot 1 is the session's partner (made and
// removed with them, as the one body of the two-player mod); slots 2 and 3 are stand-ins made with F8: they mirror
// the partner (a partner connected when made) or follow your own pose (none), so several bodies can be tested with
// one partner, or on one PC. Every helper module keeps its own per-body state by the thread's body slot
// (game::BodySlotScope, set around each body's work below).

struct AnimAt {
    std::uint32_t seq;
    game::AnimVars anim;
};
struct HeldPulse {
    std::uint16_t index, id;
    unsigned long long updates;  // BodyModelUpdates when fired
    int frames;                  // frames since
};
struct PulseStats {
    unsigned fired = 0, late = 0, ended = 0, unevaluated = 0, merged = 0, bad_table = 0, failed = 0, logged = 0,
             unlogged = 0, dropped_at = 0;
    ULONGLONG since = 0;
};
// What placing the body and setting its animation cost the game thread (the frame rate drops while a body exists:
// this says whether it is our work). Logged every 30 s while a body exists.
struct Cost {
    double place_ms = 0, anim_ms = 0, worst_ms = 0;
    std::uint64_t frames = 0;
    ULONGLONG since = 0;
};

enum class Source { partner, you };

struct Body {
    int slot = 0;
    bodies::SuitColour colour = bodies::SuitColour::blue;  // of the player it shows, for the scan glow
    void* body = nullptr;     // the entity we made; null when there is none
    void* player = nullptr;   // its own PlayerGame (one per slot: a Player binds one entity), kept for the session
    ULONGLONG made_ms = 0;
    std::uint64_t made_order = 0;  // F9 removes the newest
    Source source = Source::partner;
    bool stand_in = false;    // an F8 extra (slot 2 or 3)
    bool auto_made = false;   // made by the partner rule (an F8 body stays without a partner, for tests)
    void* removing = nullptr; // a body the game was asked to remove and has not yet (F9 is deferred)
    ULONGLONG removing_ms = 0;
    std::vector<void*> baggage;     // baggage nodes the body registered (new in the manager's list after create)
    int frames_after_removal = -1;  // logs the baggage tree on the first frames after the game removed the body
    int drop_frames = -1;           // frames spent deleting the baggage the removed body dropped (-1: none pending)
    int checkpoint = 0;             // "still running" log lines after creating it
    std::uint64_t moves = 0;
    bool solid = false;             // MakeSolid done (or given up) for this body
    bool since_load = false;        // it existed when the local player's entity last changed (a load)
    // The worn parts of its player the body lacks, made for it (WearSet, issue #36): ours, its resource and GUID, and
    // what ours was last pinned with, so a part moving from the belt to the hand is pinned again.
    struct Worn { void* res = nullptr; void* part = nullptr; std::array<std::uint8_t, 16> guid{}; bool pinned = false;
                  net::WornPart pin; net::ItemLook told; };  // told: the look its part was last given
    void* worn_body = nullptr;
    ULONGLONG worn_scan_ms = 0;
    ULONGLONG worn_quiet_ms = 0;  // last seen hidden by a scene, or a load: no part is made, removed or loaded until 3 s later
    bool worn_quiet = false;
    std::vector<Worn> worn;
    Worn canteen;             // the body's own canteen, and what it was last pinned with
    std::vector<Worn> held;   // the copies of the cargo in its hands, the same
    std::vector<std::array<std::uint8_t, 16>> worn_missing;  // GUIDs not loaded here (logged once each)
    ULONGLONG mesh_sync_ms = 0;  // SyncMeshSwitches, every 200 ms

    // The partner's animation variables, as the network brought them (src/net/anim.hpp): the body's own values to
    // begin with, then each received entry on top. Empty until the first block for this body.
    game::AnimVars partner_anim;
    bool partner_anim_logged = false;
    bool partner_anim_mismatch = false;  // logged; cleared when they match
    // The partner's poses, played back smoothly a little behind (src/net/interp.hpp), each with the animation
    // variables as they stood when it came, so the animation stays in step with the position.
    net::PoseTimeline timeline;
    std::deque<AnimAt> anim_at;  // oldest first
    LARGE_INTEGER last_frame{};  // for the time between frames
    // The partner's animation pulses (docs/re/partner-actions-spec.md (5.3)): queued until the playback shows their
    // pose, then fired for one evaluation of the body's graph.
    net::PulseQueue pulse_queue;
    std::vector<HeldPulse> held_pulses;
    std::vector<net::QueuedPulse> pulse_due;
    game::TagWatch tags;
    game::MeleeWatch melee;
    game::WindWatch wind;
    wind::MaskChange mask;
    PulseStats pulse_stats;
    unsigned pulse_logs = 0;  // fired / ended lines, per body
    Cost cost;

    std::vector<void*> hidden_parts;  // HideParts
    bool belts_off = false;           // BeltsAsBackpack
    std::vector<void*> room_hidden;   // HideRoomGear
    bool in_room = false;             // its player is in the private room, since they put the room clothes on
    game::Look room_look;             // what they wore there: kept while the customization menu tries suits on
    void* pin_model = nullptr;        // the body's model when its worn parts were pinned (another suit: again)
    std::uint8_t pin_suit = 0xFF;
    ULONGLONG pin_again_ms = 0;
    bool room_scene = false;          // its player's private-room action (a scene) is playing: animation held
    std::deque<std::pair<ULONGLONG, game::AnimVars>> anim_history;  // the last ~2 s of partner_anim (room scenes)
    ULONGLONG room_checked_ms = 0;
    bool room_parts_logged = false;         // the parts the room keeps shown, logged once per visit
    ULONGLONG parts_logged_ms = 0;
    double room[2] = {0, 0};  // MakeRoom
    bool walk_through = false;  // it sits in a vehicle: not solid
    ULONGLONG room_ms = 0;
    bool room_logged = false;
    double drawn[3] = {0, 0, 0};  // where it was drawn, and on which frame (later slots keep away from it)
    std::uint64_t drawn_frame = 0;
    ULONGLONG markers_ms = 0;
    ULONGLONG equip_ms = 0;  // ApplyEquipmentShown
};
Body g_bodies[bodies::kSlots];
std::uint64_t g_made_counter = 0;
std::uint64_t g_frame = 0;
bodies::CreateGate g_create_gate;  // never two creates in one frame

bool g_was_down[6] = {};

// F10 "follow me": every body gets the local player's own pose from a little ago, a little to the side (per slot,
// bodies_logic.hpp), as if it came from the network (same path as a real partner's poses). The stand-ins with no
// partner always do.
bool g_follow = false;
struct Sample {
    ULONGLONG ms;
    game::WorldTransform at;
    game::AnimVars anim;  // its animation inputs at that moment (empty if unreadable)
};
std::vector<Sample> g_trail;  // the local player's recent poses, oldest first
ULONGLONG g_trail_ms = 0;     // recorded once per frame

bool Follows(const Body& b) { return g_follow || (b.stand_in && b.source == Source::you); }

// Records the local player's pose and animation inputs (once per frame); keeps kMaxFollowDelayMs of them.
void RecordTrail(ULONGLONG now, void* local_entity) {
    if (now == g_trail_ms) return;
    g_trail_ms = now;
    game::WorldTransform t;
    if (!local_entity || !game::GetWorldTransform(local_entity, &t)) return;
    g_trail.push_back({now, t, {}});
    game::ReadAnimVars(local_entity, &g_trail.back().anim);
    std::size_t old = 0;  // drop samples older than the newest one at least the longest delay old
    while (old + 1 < g_trail.size() && now - g_trail[old + 1].ms >= bodies::kMaxFollowDelayMs) ++old;
    g_trail.erase(g_trail.begin(), g_trail.begin() + static_cast<std::ptrdiff_t>(old));
}

// True (and *out, *anim) once a sample FollowDelayMs(slot) old is available: the newest at least that old.
// *anim points into the trail: valid until the next RecordTrail.
bool FollowPose(int slot, ULONGLONG now, net::Pose* out, const game::AnimVars** anim) {
    const ULONGLONG delay = bodies::FollowDelayMs(slot);
    const Sample* s = nullptr;
    for (const Sample& t : g_trail)
        if (now - t.ms >= delay) s = &t;
    if (!s) return false;
    out->flags = net::Pose::kHasEntity;
    const double side = bodies::FollowSide(slot);
    for (int i = 0; i < 3; ++i) out->pos[i] = s->at.pos[i] + side * s->at.rot[i];  // rot[0..2]: right
    for (int i = 0; i < 9; ++i) out->rot[i] = s->at.rot[i];
    *anim = &s->anim;
    return true;
}

// Loading screens, fast travel, save reloads: the local player's entity goes away or is replaced. Until a new one has
// stood for kSettleMs, the bodies are left alone (not placed, dressed, animated, made or removed): the world around
// them may be half torn down or half built. The game may remove a body itself meanwhile; see ForgetIfGameRemoved.
constexpr ULONGLONG kSettleMs = 3000;
void* g_local_seen = nullptr;
ULONGLONG g_local_since = 0;
bool g_ready = false;        // the local player's entity has been the same for kSettleMs
bool g_loading = false, g_cutscene = false;  // from the game's state (logged when they change)
ULONGLONG g_load_began_ms = 0, g_load_log_ms = 0;  // LogBodyLoad
bool g_load_logged = false;

int CountBodies() {
    int n = 0;
    for (int s = 1; s <= kMaxBodies; ++s) n += g_bodies[s].body ? 1 : 0;
    return n;
}

// Drops the queue and every held pulse; `end_held`: the body still lives, set the held ones back to 0 first.
void DropPulses(Body& b, bool end_held) {
    if (end_held && b.body)
        for (const HeldPulse& h : b.held_pulses) game::EndPulse(b.body, h.index, 0);
    b.held_pulses.clear();
    game::ForgetPulses(b.slot);
    b.pulse_queue.Clear();
    b.tags.Stop();
    b.melee = {};
    b.wind = {};
}

void ResetPlayback(Body& b) {
    b.timeline.Reset();
    b.anim_at.clear();
    b.anim_history.clear();
    b.last_frame.QuadPart = 0;
    DropPulses(b, false);
}

void PulseLog(Body& b, ULONGLONG now) {
    PulseStats& st = b.pulse_stats;
    if (!st.since) st.since = now;
    if (now - st.since < 10000) return;
    const unsigned dropped = b.pulse_queue.Dropped() - st.dropped_at;
    if (st.fired || dropped || st.bad_table || st.failed)
        LOG("[pulse] body %d 10 s: fired %u (%u late, over %llu ms; %u not logged), dropped %u (waited %llu ms or "
            "more, or overflow), ended %u (%u with no body evaluation within 3 frames), merged into a held one %u, "
            "wrong table %u, not fired (not a bool) %u, queued now %zu",
            b.slot, st.fired, st.late, net::kPulseLateMs, st.unlogged, dropped, net::kPulseMaxWaitMs, st.ended,
            st.unevaluated, st.merged, st.bad_table, st.failed, b.pulse_queue.Size());
    const unsigned at = b.pulse_queue.Dropped();
    st = {};
    st.since = now, st.dropped_at = at;
}

// Before this frame's ApplyAnimVars: ends the held pulses THIS body's graph has evaluated (its own model update
// count, mute.cpp), or that waited more than 3 frames for it, writing back the playback's value (normally 0).
void EndPulses(Body& b, const game::AnimVars* anim) {
    const unsigned long long updates = game::BodyModelUpdates(b.slot);
    for (std::size_t i = 0; i < b.held_pulses.size();) {
        HeldPulse& h = b.held_pulses[i];
        ++h.frames;
        if (updates == h.updates && h.frames <= 3) {
            ++i;
            continue;
        }
        std::uint8_t value = 0;
        if (anim && h.index < anim->values.size()) std::memcpy(&value, anim->values[h.index].data(), 1);
        game::EndPulse(b.body, h.index, value);
        ++b.pulse_stats.ended;
        if (updates == h.updates) ++b.pulse_stats.unevaluated;
        if (b.pulse_logs < 200 || updates == h.updates)
            LOG("[pulse] body %d ended: index %u, id %u after %d frame(s), %llu body model update(s) between%s; set "
                "back to %u", b.slot, h.index, h.id, h.frames, updates - h.updates,
                updates == h.updates ? " (NONE: ended anyway)" : "", value);
        b.held_pulses.erase(b.held_pulses.begin() + static_cast<std::ptrdiff_t>(i));
    }
}

// After this frame's ApplyAnimVars: fires the queued pulses the shown pose has reached.
void FirePulses(Body& b, std::uint32_t shown_seq, ULONGLONG now) {
    b.pulse_due.clear();
    b.pulse_queue.Due(shown_seq, now, &b.pulse_due);
    for (const net::QueuedPulse& q : b.pulse_due) {
        const ULONGLONG delay = now - q.arrival_ms;
        if (std::any_of(b.held_pulses.begin(), b.held_pulses.end(),
                        [&](const HeldPulse& h) { return h.index == q.index; })) {
            ++b.pulse_stats.merged;  // still 1 from the last one: the graph sees one rise
            continue;
        }
        // (No never-pulse list exists yet: the mirror writes every variable. Add its indices here when it does.)
        if (!game::FirePulse(b.body, q.index)) {
            ++b.pulse_stats.failed;
            continue;
        }
        b.held_pulses.push_back({q.index, q.id, game::BodyModelUpdates(b.slot), 0});
        ++b.pulse_stats.fired;
        if (delay > net::kPulseLateMs) ++b.pulse_stats.late;
        if (b.pulse_logs < 200) {
            ++b.pulse_logs;
            char name[64];
            game::AnimVarName(b.partner_anim.hash, q.index, name, sizeof(name));
            LOG("[pulse] body %d fired: index %u %s, id %u, pose seq %u at shown seq %u, %llu ms after it came%s",
                b.slot, q.index, name, q.id, q.seq, shown_seq, delay, delay > net::kPulseLateMs ? " (LATE)" : "");
        } else {
            ++b.pulse_stats.unlogged;
        }
        // The pick-up tags are watched after pick-up pulses only (Is_Pickup, Action_Rewind, Is_Pickup_Upper_Rewind,
        // Is_UpperPickSimple): not after every foot flag.
        const bool pickup = q.index == 171 || q.index == 206 || q.index == 242 || q.index == 286;
        if (pickup && !b.tags.Active()) b.tags.Start(now);
    }
}

// The animation variables for the pose `seq` being shown: the newest kept at or before it.
const game::AnimVars* AnimFor(Body& b, std::uint32_t seq) {
    while (b.anim_at.size() > 1 && !net::PoseNewer(b.anim_at[1].seq, seq)) b.anim_at.pop_front();
    return b.anim_at.empty() ? nullptr : &b.anim_at.front().anim;
}

double Ms(const LARGE_INTEGER& a, const LARGE_INTEGER& b) {
    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);
    return (b.QuadPart - a.QuadPart) * 1000.0 / freq.QuadPart;
}

void LogCost(Body& b, ULONGLONG now) {
    Cost& c = b.cost;
    if (!c.since) c.since = now;
    if (now - c.since < 30000 || !c.frames) return;
    LOG("[puppet] body %d: our work per frame over %llu s: placing %.3f ms, animation %.3f ms (worst frame %.2f ms; "
        "%llu frames, %.0f a second)", b.slot, (now - c.since) / 1000, c.place_ms / c.frames, c.anim_ms / c.frames,
        c.worst_ms, c.frames, c.frames * 1000.0 / (now - c.since));
    c = {};
    c.since = now;
}

double FrameMs(Body& b) {
    LARGE_INTEGER now, freq;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    const double ms = b.last_frame.QuadPart ? (now.QuadPart - b.last_frame.QuadPart) * 1000.0 / freq.QuadPart : 0;
    b.last_frame = now;
    return ms;
}

// ---- The frame rate by body count (docs/three-player.md): what each body costs ----
// Every 10 s: for each number of bodies seen in that time (0..3), the frames, their rate and our whole Tick's cost.
struct PerfBucket {
    std::uint64_t frames = 0;
    double frame_ms = 0, tick_ms = 0, worst_tick_ms = 0;
};
bool CollectChildren(void* entity, int depth, std::vector<void*>& out);
PerfBucket g_perf[bodies::kSlots];
ULONGLONG g_perf_since = 0;
LARGE_INTEGER g_perf_last{};

void PerfLog(ULONGLONG now, int bodies_now, double tick_ms, bool debug_keys) {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    const double frame_ms = g_perf_last.QuadPart ? Ms(g_perf_last, t) : 0;
    g_perf_last = t;
    PerfBucket& p = g_perf[std::clamp(bodies_now, 0, kMaxBodies)];
    if (frame_ms > 0 && frame_ms < 1000) ++p.frames, p.frame_ms += frame_ms;  // not across a load's long stall
    p.tick_ms += tick_ms;
    p.worst_tick_ms = std::max(p.worst_tick_ms, tick_ms);
    if (!g_perf_since) g_perf_since = now;
    if (now - g_perf_since < 10000) return;
    char line[512];
    int len = 0;
    bool any_body = false;
    for (int n = 0; n <= kMaxBodies; ++n) {
        const PerfBucket& b = g_perf[n];
        if (!b.frames) continue;
        any_body |= n > 0;
        len += std::snprintf(line + len, sizeof(line) - static_cast<std::size_t>(len),
                             "%s%d bod%s: %llu frames, %.1f fps, our tick %.3f ms/frame (worst %.2f)",
                             len ? "; " : "", n, n == 1 ? "y" : "ies", b.frames, b.frames * 1000.0 / b.frame_ms,
                             b.tick_ms / b.frames, b.worst_tick_ms);
        if (len >= static_cast<int>(sizeof(line)) - 1) break;
    }
    // Each body's child entities now (2026-12-10: frames were lost after cutscenes; a count that only grows would be
    // parts made again and never removed).
    for (int n = 1; n <= kMaxBodies && len < static_cast<int>(sizeof(line)) - 40; ++n) {
        if (!g_bodies[n].body) continue;
        std::vector<void*> parts;
        CollectChildren(g_bodies[n].body, 0, parts);
        len += std::snprintf(line + len, sizeof(line) - static_cast<std::size_t>(len), "%s body %d parts %zu",
                             n == 1 || !g_bodies[n - 1].body ? ";" : ",", n, parts.size());
    }
    if (len > 0 && (any_body || debug_keys)) LOG("[perf] 10 s: %s", line);
    for (PerfBucket& b : g_perf) b = {};
    g_perf_since = now;
}

void TakePartnerAnim(Body& b, const net::AnimBlock* block) {
    if (!block || block->entries.empty() || !b.body) return;
    if (block->hash != b.partner_anim.hash || block->count != b.partner_anim.values.size()) {
        // Start again from the body's own values: a new body's graph can still be loading (fewer variables), and the
        // partner's table may differ (another game version). Skipped until they match; the sender repeats every
        // value within a few packets, so nothing is lost for long.
        game::AnimVars own;
        if (!game::ReadAnimVars(b.body, &own)) return;
        if (block->hash != own.hash || block->count != own.values.size()) {
            if (!b.partner_anim_mismatch)
                LOG("[puppet] body %d: the partner's animation table differs from the body's (%u vars, hash %08X; "
                    "body %zu, %08X): not used until they match (the body still loading, or another game version)",
                    b.slot, block->count, block->hash, own.values.size(), own.hash);
            b.partner_anim_mismatch = true;
            return;
        }
        if (b.partner_anim_mismatch) LOG("[puppet] body %d: the partner's animation table matches the body's now", b.slot);
        b.partner_anim_mismatch = false;
        b.partner_anim = std::move(own);
        b.anim_at.clear();  // kept for the old table
    }
    for (const net::AnimEntry& e : block->entries)
        if (e.type == b.partner_anim.types[e.index]) b.partner_anim.values[e.index] = e.value;
    if (!b.partner_anim_logged)
        LOG("[puppet] body %d: the partner's animation arrives: %zu entries in the first block", b.slot,
            block->entries.size());
    b.partner_anim_logged = true;
}

bool GameHasFocus() {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

// True once per press (the key went down since the last frame).
bool Pressed(int vk, int slot) {
    const bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
    const bool pressed = down && !g_was_down[slot];
    g_was_down[slot] = down;
    return pressed;
}

std::uint64_t Flags(void* entity) {
    std::uint64_t f = 0;
    __try {
        f = *reinterpret_cast<const std::uint64_t*>(static_cast<const char*>(entity) + 0x98);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return f;
}

// Entity flags bit 10: "remove with the parent". When an entity is removed, the engine detaches every child and removes
// only those with this bit (0x176040, docs); the others stay in the world on their own (the boots, after F9).
constexpr std::uint64_t kRemoveWithParent = 0x400;

bool SetRemoveWithParent(void* entity) {
    __try {
        _InterlockedOr64(reinterpret_cast<volatile long long*>(static_cast<char*>(entity) + 0x98), kRemoveWithParent);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void* Field(void* object, std::size_t off) {
    void* v = nullptr;
    if (object) game::ReadMemory(static_cast<char*>(object) + off, &v, sizeof(v));
    return v;
}

// DSPlayerEntity+0x5668 is its map marker; a second DSPlayerEntity takes over the "player marker" (docs).
void LogMarkers(const Body& b, void* local_entity) {
    LOG("[puppet] body %d map markers: yours %p, the body's %p; backpack markers: yours %p, the body's %p; the body's "
        "Player %p (ours %p), our Player's entity %p",
        b.slot, Field(local_entity, 0x5668), Field(b.body, 0x5668), Field(game::BackpackComponentOf(local_entity), 0x5A80),
        Field(game::BackpackComponentOf(b.body), 0x5A80), Field(b.body, 0x338), b.player, Field(b.player, 0x48));
}

// The body's child entities (first child Entity+0x88, next sibling +0x90, parent +0x80; docs): its backpack, equipment,
// weapons and model parts. Depth first, children before their parent.
// False if a limit was hit (then the list is not complete).
bool CollectChildren(void* entity, int depth, std::vector<void*>& out) {
    void* c = Field(entity, 0x88);
    if (c && depth > 6) return false;
    for (int n = 0; c; ++n) {
        if (n >= 128 || out.size() >= 512 || !CollectChildren(c, depth + 1, out)) return false;
        out.push_back(c);
        c = Field(c, 0x90);
    }
    return true;
}

// While the body is hidden (a cutscene), its mesh is hidden by ModelControl but its child entities (boots, backpack,
// its attachments, equipment) are drawn on their own: each one is hidden too, and shown again after. Checked every frame
// while hidden: a part made later, or shown again by the room, the floor's cargo, a character or a power, stood in the air
// without the body for up to half a second (public #16). The hidden override (flag bit 2, game::SetEntityHidden) is
// used when found: the game's per-frame equipment update sets the visible bit of the backpack and its options again
// every frame (the backpack stayed on screen in cutscenes, 2026-12-10), but never touches bit 2. Without it, the
// visible bit (the old way, which the game undoes for those parts).
bool HidePart(void* p, bool hidden) {
    if (game::Get().entity_set_hidden) return game::SetEntityHidden(p, hidden);
    return game::SetEntityVisible(p, !hidden);
}
bool PartShown(const void* p) {
    return game::Get().entity_set_hidden ? !game::EntityHiddenOverride(p) : game::EntityVisible(p);
}

void HideParts(Body& b, bool hidden, ULONGLONG now) {
    if (!b.body) return;
    if (!hidden) {
        if (b.hidden_parts.empty()) return;
        std::vector<void*> now_parts;
        CollectChildren(b.body, 0, now_parts);
        int shown = 0;
        for (void* p : b.hidden_parts)  // only those still the body's (a removed part's memory may be reused)
            if (std::find(now_parts.begin(), now_parts.end(), p) != now_parts.end() && HidePart(p, false)) ++shown;
        LOG("[puppet] body %d's parts shown again: %d of %zu", b.slot, shown, b.hidden_parts.size());
        b.hidden_parts.clear();
        b.room_checked_ms = 0;  // in the room: its gear goes again in this same frame (HideRoomGear)
        return;
    }
    std::vector<void*> parts;
    CollectChildren(b.body, 0, parts);
    int hid = 0, again = 0;
    for (void* p : parts)
        if (PartShown(p) && HidePart(p, true)) {
            if (std::find(b.hidden_parts.begin(), b.hidden_parts.end(), p) == b.hidden_parts.end())
                b.hidden_parts.push_back(p), ++hid;
            else
                ++again;  // shown again by the game: should stay 0 with the hidden override
        }
    if (!hid && (!again || now - b.parts_logged_ms < 500)) return;
    b.parts_logged_ms = now;
    LOG("[puppet] body %d is hidden: %d of its %zu part(s) hidden too%s (%s)", b.slot, hid, parts.size(),
        again ? ", and some the game had shown again" : "",
        game::Get().entity_set_hidden ? "hidden override" : "visible bit");
}

// The private room (2026-12-10): a player there wears suit 2 (EDSPlayerModelType PrivateRoom), or 5 (Naked) in the
// shower, and the game takes their gear off; the copies kept showing it. While the body's player wears one of those,
// these equipment entities (and what is attached to them) get the hidden override; shown again when the suit changes.
// 2026-12-11 test: besides the backpack, BB pod and BB, the copy kept its Odradek, pouches and straps (the owner asked
// for them gone), and put its whole gear back on for the 3 s the host wore suit 5.
constexpr std::uint8_t kRoomSuit = 2, kShowerSuit = 5;
// 2026-12-11 second test: hiding only the equipment slots' own entities left the chiral crystal container, straps and a
// piece of the Odradek on the copy: the hidden override does not reach what hangs below them. Hiding every child part
// then took the head and hair too (solo test, 945ec9b). So: every equipment slot's entity and everything attached below
// it, except the cap. The body's own parts (head, hair) are not under a
// slot. What stays shown is logged once per room visit (class, children), to find anything still missed.
// Keep the cap. Hide the glasses and their children until the copy leaves the room (#90).
constexpr int kRoomKept[] = {11};

// Whether p is `top` or attached below it (parent Entity+0x80), up to the body.
bool Under(void* p, void* top, void* body) {
    for (int n = 0; p && n < 16 && p != body; ++n, p = Field(p, 0x80))
        if (p == top) return true;
    return false;
}

void HideRoomGear(Body& b, bool in_room, ULONGLONG now) {
    if (!b.body || !game::Get().entity_set_hidden) return;
    if (!in_room) {
        if (b.room_hidden.empty()) return;
        std::vector<void*> parts;
        CollectChildren(b.body, 0, parts);
        int shown = 0;
        auto worn = [&](void* p) {
            return std::any_of(b.worn.begin(), b.worn.end(), [p](const Body::Worn& w) { return w.part == p; });
        };
        for (void* p : b.room_hidden)  // only those still the body's (a removed part's memory may be reused)
            if ((std::find(parts.begin(), parts.end(), p) != parts.end() || worn(p)) && game::SetEntityHidden(p, false))
                ++shown;
        LOG("[puppet] body %d left the private room: %d of its parts shown again", b.slot, shown);
        b.room_hidden.clear();
        b.room_parts_logged = false;
        return;
    }
    if (now - b.room_checked_ms < 500) return;
    b.room_checked_ms = now;
    // A worn part pinned to the head (cap, glasses) stays, shown as its player's is (the owner, 2026-12-19). One with no
    // pin would float.
    const auto pinned_worn = [&](void* p) {
        return std::any_of(b.worn.begin(), b.worn.end(), [p](const Body::Worn& w) { return w.part == p && w.pinned; });
    };
    std::vector<void*> slots;  // the equipment entities to hide below
    for (int i = 0; i <= 18; ++i)
        if (std::find(std::begin(kRoomKept), std::end(kRoomKept), i) == std::end(kRoomKept))
            if (void* e = game::EquipmentEntity(b.body, i)) slots.push_back(e);
    std::vector<void*> parts;
    CollectChildren(b.body, 0, parts);
    // #90: slot 12 can be empty even with a glasses child. Only inspect this body's
    // descendants. Never search the room or touch the local player's equipment.
    for (void* p : parts) {
        if (!game::FindComponent(p, "DSPlayerGlasses") || pinned_worn(p)) continue;
        if (std::find(slots.begin(), slots.end(), p) == slots.end()) {
            slots.push_back(p);
            if (!b.room_parts_logged) LOG("[puppet] body %d has glasses outside its room slots", b.slot);
        }
    }
    int hid = 0;
    // Weapons and tools left on the body: a black rod hung in the air behind the copy in its room clothes.
    for (void* p : parts)
        if (Field(p, 0x80) == b.body && std::strcmp(game::ClassName(p), ".?AVDSWeaponEntity@@") == 0) slots.push_back(p);
    for (const Body::Worn& w : b.worn) {
        if (!w.part) continue;
        if (w.pinned) {
            if (std::erase(b.room_hidden, w.part) && game::EntityHiddenOverride(w.part)) game::SetEntityHidden(w.part, false);
            continue;
        }
        slots.push_back(w.part);
        if (game::EntityHiddenOverride(w.part) || !game::SetEntityHidden(w.part, true)) continue;
        if (std::find(b.room_hidden.begin(), b.room_hidden.end(), w.part) == b.room_hidden.end())
            b.room_hidden.push_back(w.part);
        ++hid;
    }
    std::string kept;
    for (void* p : parts) {
        bool below = false;
        for (void* e : slots) below |= Under(p, e, b.body);
        for (const Body::Worn& w : b.worn) below &= !(w.pinned && w.part && Under(p, w.part, b.body));
        if (!below) {
            if (!b.room_parts_logged && Field(p, 0x80) == b.body && kept.size() < 600)
                (((kept += ' ') += game::ClassName(p)) += Field(p, 0x88) ? "(+)" : "");
            continue;
        }
        if (game::EntityHiddenOverride(p) || !game::SetEntityHidden(p, true)) continue;
        if (std::find(b.room_hidden.begin(), b.room_hidden.end(), p) == b.room_hidden.end()) b.room_hidden.push_back(p);
        ++hid;
    }
    if (hid) LOG("[puppet] body %d is in the private room: %d of its %zu part(s) hidden (gear slots but cap)",
                 b.slot, hid, parts.size());
    if (!b.room_parts_logged) {
        b.room_parts_logged = true;
        LOG("[puppet] body %d in the room keeps these direct parts ((+) = with parts below):%s", b.slot, kept.c_str());
    }
}

// The BB pod's cord (5326EE60) is a part of its own, in no equipment slot: the pod was hidden as its player's and the cord
// stayed, a pipe in the air (the owner, 2026-12-24). It shows only while the copy's pod does.
void CordAsPod(Body& b) {
    if (!b.body) return;
    void* pod = game::EquipmentEntity(b.body, 2);
    const bool want = pod && game::EntityVisible(pod);
    std::vector<void*> parts;
    CollectChildren(b.body, 0, parts);
    for (void* p : parts) {
        if (Field(p, 0x80) != b.body || !game::FindComponent(p, "DSBBPodCordControllerComponent")) continue;
        if (game::EntityVisible(p) == want || !game::SetEntityVisible(p, want)) continue;
        static int s_logs = 0;
        if (s_logs++ < 40) LOG("[equip] body %d: the BB pod's cord %p %s, as the pod", b.slot, p, want ? "shown" : "hidden");
    }
}

// The belts between a backpack and its player: one part spans both (DSPlayerBackpackBeltComponent, down to the legs), the other is what
// hangs on the backpack itself. The game shows the second instead of the first while the backpack is off ([R], 2026-12-28 22:30:31.891);
// on a copy the first was drawn out to where the backpack stood. Each frame while it is off, and once when it is on again. The first by
// the hidden override: the game set its visible bit again every frame (22:52:30).
void BeltsAsBackpack(Body& b, bool off) {
    if (!b.body || (!off && !b.belts_off)) return;
    std::vector<void*> parts;
    CollectChildren(b.body, 0, parts);
    for (void* p : parts) {
        const bool belt = game::FindComponent(p, "DSPlayerBackpackBeltComponent") != nullptr;
        if (!belt && !game::FindComponent(p, "DSPlayerBackpackHookComponent")) continue;
        const bool want = belt != off;
        if ((belt ? PartShown(p) : game::EntityVisible(p)) == want) continue;
        if (!(belt ? HidePart(p, off) : game::SetEntityVisible(p, want))) continue;
        static int s_logs = 0;
        if (s_logs++ < 40) LOG("[backpack] body %d: its %s %p %s, its backpack is %s", b.slot, belt ? "belts" : "loose belts", p, want ? "shown" : "hidden", off ? "off" : "on");
    }
    b.belts_off = off;
    if (!off) b.room_checked_ms = 0;  // on again in the room: hidden there with the backpack
}

// Each slot has its own PlayerGame (Player::SetEntity binds one entity; a second body on one Player would unbind
// the first). Made once per slot and kept for the session (never released, as the two-player one).
void MakePlayer(Body& b) {
    if (b.player) {
        LOG("[puppet] body %d's Player already exists (%p)", b.slot, b.player);
        return;
    }
    b.player = game::CreatePartnerPlayer();
    LOG("[puppet] body %d's Player: %s", b.slot, b.player ? "made (F8 makes the body)" : "failed (see above)");
}

// `at_pose`: where to put it (the partner's pose); null: 3 m to the right of the local player (stand-ins: their
// follow side). Never two creates in one frame (g_create_gate): false then, and nothing was tried.
bool Make(Body& b, void* local_entity, const net::Pose* at_pose = nullptr) {
    const game::BodySlotScope scope(b.slot);
    if (b.body) {
        LOG("[puppet] there is already a body in slot %d (%p): F9 removes it", b.slot, b.body);
        return true;
    }
    // Only this slot's own removal holds it off: another slot's body being removed does not.
    if (b.removing || b.drop_frames >= 0) {
        LOG("[puppet] body %d: the last body in this slot is still being removed by the game: try again in a moment",
            b.slot);
        return true;
    }
    if (!g_create_gate.Take(g_frame)) {
        LOG("[puppet] body %d: another body was made this frame: next frame", b.slot);
        return false;
    }
    game::ForgetLook();  // a suit load of the last body in this slot
    game::ForgetDirt();
    game::ForgetBackpack();
    if (!local_entity) {
        LOG("[puppet] no local player yet");
        return true;
    }
    if (!g_ready) {
        LOG("[puppet] the world is still loading: try again in a moment");
        return true;
    }
    void* res = game::PlayerResourceFrom(local_entity);
    LOG("[puppet] body %d: local player entity %p (%s), resource caught at load %p (%s); bodies now %d", b.slot,
        local_entity, game::ClassName(local_entity), res, game::ClassName(res), CountBodies());
    if (!res) {
        LOG("[puppet] the player's resource was not caught (was the save loaded with this mod?): not creating anything");
        return true;
    }
    if (!b.player && b.slot != 1) MakePlayer(b);  // a stand-in's own Player: made with it (F7 is slot 1's)
    if (!b.player) {
        LOG("[puppet] no partner Player yet (F7 makes one)");
        return true;
    }
    game::WorldTransform at;
    if (!game::GetWorldTransform(local_entity, &at)) return true;
    if (at_pose) {
        for (int i = 0; i < 3; ++i) at.pos[i] = at_pose->pos[i];
        for (int i = 0; i < 9; ++i) at.rot[i] = at_pose->rot[i];
    } else {
        // 3 m to the right (slot 1, as before: not inside the player or the camera); a stand-in on its follow side.
        const double side = b.slot == 1 ? 3.0 : bodies::FollowSide(b.slot);
        for (int i = 0; i < 3; ++i) at.pos[i] += side * at.rot[i];
    }
    LOG("[puppet] body %d: calling the game's create (if the log stops here, the game hung inside it)", b.slot);
    const std::vector<void*> before = game::BaggageNodes();
    b.body = game::CreateEntityForPlayer(res, at, b.player);
    game::RegisterBody(b.slot, b.body);       // its model updates and animation state are counted as this slot's
    game::IgnoreTriggersFor(b.slot, b.body);  // the partner's walk sets off nothing in this world (story, facts, areas)
    game::ForgetMirror();  // a new body can get the last one's address
    b.baggage.clear();
    for (void* n : game::BaggageNodes())
        if (std::find(before.begin(), before.end(), n) == before.end()) b.baggage.push_back(n);
    char when[64];
    std::snprintf(when, sizeof(when), "after making body %d (* = the body's)", b.slot);
    game::LogBaggage(when, b.baggage);
    game::LogBaggageSlots("after making it", b.baggage);
    if (!b.body) {
        LOG("[puppet] creating body %d failed (see above)", b.slot);
        return true;
    }
    game::DressLikePlayer(b.body, local_entity);
    game::SetBodyMover(b.slot, b.body);  // its walk animation follows the velocity of its placed poses
    if (CountBodies() == 1) g_trail.clear();  // F10: start from where you are now (not while others follow it)
    b.made_ms = GetTickCount64();
    b.made_order = ++g_made_counter;
    b.checkpoint = 0;
    b.moves = 0;
    b.solid = b.walk_through = false;
    b.partner_anim = {};
    b.partner_anim_logged = false;
    b.partner_anim_mismatch = false;
    b.pulse_logs = 0;
    b.room[0] = b.room[1] = 0, b.room_ms = 0, b.room_logged = false;
    b.drawn_frame = 0;
    ResetPlayback(b);
    b.cost = {};
    game::WorldTransform got{};
    game::GetWorldTransform(b.body, &got);
    const std::uint64_t flags = Flags(b.body);
    LOG("[puppet] made body %d: %p (%s), flags 0x%llX (added to the entity manager: %s), at %.2f %.2f %.2f (asked "
        "%.2f %.2f %.2f); %s; bodies now %d", b.slot, b.body, game::ClassName(b.body), flags,
        (flags >> 28) & 1 ? "yes" : "no", got.pos[0], got.pos[1], got.pos[2], at.pos[0], at.pos[1], at.pos[2],
        !b.stand_in ? "the partner's" : b.source == Source::partner ? "a stand-in mirroring the partner"
                                                                    : "a stand-in following you",
        CountBodies());
    LOG("[puppet] the local player still controls its own entity: %s", game::LocalPlayerEntity() == local_entity ? "yes" : "NO");
    LogMarkers(b, local_entity);
    std::snprintf(when, sizeof(when), "after making body %d", b.slot);
    game::LogMarkerCategories(when);
    return true;
}

std::string GuidText(const std::array<std::uint8_t, 16>& g);

void Remove(Body& b) {
    if (b.body && g_ready) floor::TakeOffBody(b.slot);  // real cargo first: without it the pieces lost their entity
    const game::BodySlotScope scope(b.slot);
    if (!b.body) {
        LOG("[puppet] no body to remove in slot %d", b.slot);
        return;
    }
    if (!g_ready) {  // its removal touches your baggage and the global player state, which a load is rebuilding
        LOG("[puppet] the world is still loading: body %d is removed once it is ready", b.slot);
        return;
    }
    game::ForgetWeapons(false);    // its guns are its children: they go with it
    game::ForgetShownCargo(true);  // the display copies off its slots first: they must not go with it
    game::LogBaggage("before removing the body", b.baggage);
    game::LogBaggageSlots("before removing it", b.baggage);
    const int cut = game::CutBaggageCrossLinks(b.baggage);
    if (cut) game::LogBaggage("after cutting its links to other baggage", b.baggage);
    std::vector<void*> children;
    if (!CollectChildren(b.body, 0, children)) {
        LOG("[puppet] body %d's child entities go deeper or wider than expected (%zu read): not removing it", b.slot,
            children.size());
        return;
    }
    if (floor::LetGoOfLoose(children)) children.clear(), CollectChildren(b.body, 0, children);  // cargo on the ground stays there
    LOG("[puppet] body %d has %zu child entities", b.slot, children.size());
    // The engine removes them with the body, in its own order, once they have bit 10 (most do not: they would stay in
    // the world). Not removed by us: the removal of one, run outside the body's guard, can clear the local player's
    // state (the backpack's unregisters "the player's backpack": crash, docs). So each one's removal handlers are
    // guarded like the body's first (as this slot's: the guard runs them in this body's slot, mute.cpp).
    // All guarded first: if one cannot be, nothing is changed (a wrapped handler on a body that stays is harmless).
    int guarded = 0;
    for (void* c : children) {
        const int g = game::GuardRemoval(c);
        LOG("[puppet]   child %p (%s), parent %p, flags 0x%llX: %d removal handlers guarded", c, game::ClassName(c),
            Field(c, 0x80), Flags(c), g);
        if (g < 0) {
            LOG("[puppet] could not guard child %p: not removing body %d (its children would run unguarded)", c, b.slot);
            return;
        }
        guarded += g;
    }
    // Then marked, right before the removal: the bit also makes a child follow the parent's transform (docs).
    int marked = 0;
    for (void* c : children) {
        if (Flags(c) & kRemoveWithParent) continue;
        if (SetRemoveWithParent(c) && (Flags(c) & kRemoveWithParent))
            ++marked;
        else
            LOG("[puppet]   child %p: could not mark it to go with the body (it will stay in the world)", c);
    }
    LOG("[puppet] %d child removal handlers guarded, %d children newly marked to go with the body", guarded, marked);
    // The parts made for it (WearSet) are not among its children: the scan lists them as yours ("[parts] + ... parent
    // you"), so they outlived it, one more set each time a body was made: 3 Lou on a chest (2026-12-19).
    for (const Body::Worn& w : b.worn) {
        if (!w.part || std::find(children.begin(), children.end(), w.part) != children.end()) continue;
        const int g = game::GuardRemoval(w.part);
        LOG("[puppet]   part %s made for body %d (%p): %d removal handlers guarded, removing it: %s", GuidText(w.guid).c_str(),
            b.slot, w.part, g, g >= 0 && game::RemoveEntity(w.part, false) ? "ok" : "failed");
    }
    b.worn.clear();
    b.worn_body = nullptr;
    b.mask = {};
    game::SetBodyMover(b.slot, nullptr);
    game::StopMirror(b.body, false);
    ResetPlayback(b);
    game::SetRemovingBody(b.slot, true);  // what its carriers drop into the world now is deleted once it is gone
    LOG("[puppet] removing body %d %p after %llu s, %llu moves: %s", b.slot, b.body, (GetTickCount64() - b.made_ms) / 1000,
        b.moves, game::RemoveEntity(b.body, false) ? "ok" : "failed");
    b.removing = b.body;
    b.removing_ms = GetTickCount64();
    b.body = nullptr;
    b.made_order = 0;
    b.hidden_parts.clear();
    b.room_hidden.clear();
    game::ForgetLook();
    game::ForgetDirt();
    // The game removes it at its own safe point; its MsgPrepareForRemoval unbinds the Player (vfunc +0x50(null)),
    // which Tick watches for. The Player is reused for the next body in this slot.
}

// Once the game has removed the body: our Player no longer points to it.
void WatchRemoval(Body& b, ULONGLONG now) {
    if (!b.removing || Field(b.player, 0x48) == b.removing) return;
    LOG("[puppet] the game removed body %d %p after %llu ms (our Player's entity now %p); bodies now %d", b.slot,
        b.removing, now - b.removing_ms, Field(b.player, 0x48), CountBodies());
    b.removing = nullptr;
    game::IgnoreTriggersFor(b.slot, nullptr);
    game::RegisterBody(b.slot, nullptr);
    char when[64];
    std::snprintf(when, sizeof(when), "after body %d was removed", b.slot);
    game::LogMarkerCategories(when);
    b.frames_after_removal = g_ready ? 0 : -1;  // its baggage tree is not logged during a load
    // Its drops are deleted during a load too: only the body's own (recorded inside its removal handlers), each still a
    // loose baggage with its id unchanged. Left in the world without an entity, one crashed the game 2 s later
    // (0x11D2156, 2026-12-09).
    b.drop_frames = 0;
}

// The baggage the removed body dropped (its boots) is deleted once its entity is gone too (a frame or so later).
void DeleteDrops(Body& b) {
    if (b.drop_frames < 0) return;
    const bool last = ++b.drop_frames >= 60;
    const int kept = game::DeleteBodyDrops(b.slot, last);
    if (kept == 0 || last) {
        if (kept)
            LOG("[puppet] body %d: %d dropped baggage still had an entity after %d frames: left in the world", b.slot,
                kept, b.drop_frames);
        game::SetRemovingBody(b.slot, false);
        b.drop_frames = -1;
    }
}

void LogAfterRemoval(Body& b) {
    if (b.frames_after_removal < 0) return;
    char when[80];
    std::snprintf(when, sizeof(when), "frame %d after body %d's removal", b.frames_after_removal + 1, b.slot);
    game::LogBaggage(when, b.baggage);
    if (++b.frames_after_removal >= 3) b.frames_after_removal = -1;
}

// The body comes and goes with the partner: made while a partner is connected and has a character (not loading), and
// this game has its own player; removed once they leave, time out, or load. F9 holds it off until F8 or the next
// connection. Each attempt that does not get there waits kAutoRetryMs before the next (each one logs a lot).
// Per slot (docs/three-player.md, "Network"): each other player has the body in their slot (bodies::SlotOfPlayer):
// the host's game shows guest N in slot N; a guest's shows the host in slot 1 and the other guests after it.
constexpr ULONGLONG kAutoRetryMs = 5000;
// The co-op window's "Go to partner": the target asked for (bodies::kGoNearest or a player number), or kNoGoTo.
constexpr int kNoGoTo = -2;
std::atomic<int> g_go_to{kNoGoTo};
// One other player, as the session brings them, for the body in their slot. Until their first gear message (or with
// no partner) the body wears yours.
struct Partner {
    int player = -1;              // the session's player number (0 the host, 1..3 guests), -1 none
    bool was_connected = false;
    bool has_char = false;        // from their newest pose
    bool elsewhere = false;       // they are on another continent (net::Pose::kElsewhere): no body, but `last` says where
    net::Pose last;               // their newest pose (where a new body starts)
    bool cutscene = false;        // their game is playing a cutscene (their newest pose says)
    bool held = false;            // F9 while connected, until F8, a load or a new connection
    game::BootsState boots;
    bool have_boots = false;
    bool have_gear = false;       // any gear message: their hood and Odradek drive the body, not yours
    net::Gear look;               // the newest gear message (hood, scans)
    net::Cargo cargo;             // SetCargo
    bool have_cargo = false;
    net::Backpack backpack;       // SetBackpack
    bool have_backpack = false;
    net::Dirt dirt;               // newest snapshot from this connection
    bool have_dirt = false;
    net::Worn worn;               // SetWorn
    net::MeshSet meshes;
    bool have_worn = false;
    bool have_suit = false;       // a gear message with the look: the body wears their suit and costume
    game::Look suit;
    ULONGLONG auto_next_ms = 0;
};
Partner g_partners[bodies::kSlots];
net::Cargo g_my_cargo;
net::Backpack g_my_backpack;
bool g_have_my_backpack = false;
net::Dirt g_my_dirt;
bool g_have_my_dirt = false;
net::Worn g_my_worn;
bool g_have_my_worn = false;

// Whose partner state drives body `b`: its own slot's, or slot 1's for a stand-in that mirrors the partner.
Partner& PartnerOf(const Body& b) { return g_partners[b.stand_in && b.source == Source::partner ? 1 : b.slot]; }

// Room between the Sams: when a body stands closer than kRoom to you (both put on one spot at a cutscene's end, the
// private room), it is drawn pushed away to kRoom; on the same spot, to your side: the guest's body to the host's
// left, the host's body to the guest's right (slot 1; slot 2 the other side, slot 3 the first: bodies_logic.hpp).
// Each body also keeps kRoom from the bodies of lower slots drawn this frame (they are placed first), so stand-ins on
// one spot do not stack. Eased in and out (no jump); only the drawing moves, the partner's own position is theirs.
constexpr double kRoom = 0.9;

void MakeRoom(Body& b, void* local_entity, bool host, ULONGLONG now, game::WorldTransform* at) {
    double want[2] = {0, 0};
    game::WorldTransform me{};
    if (local_entity && game::GetWorldTransform(local_entity, &me)) {
        const double rl = std::sqrt(me.rot[0] * me.rot[0] + me.rot[1] * me.rot[1]);
        const double sgn = bodies::SameSpotSide(b.slot, host);
        // On one spot: your side (your rot's first row is your right).
        const double side[2] = {rl > 1e-3 ? sgn * me.rot[0] / rl : 1.0, rl > 1e-3 ? sgn * me.rot[1] / rl : 0.0};
        const double d[3] = {at->pos[0] - me.pos[0], at->pos[1] - me.pos[1], at->pos[2] - me.pos[2]};
        double push[2];
        if (bodies::RoomPush(d, kRoom, side, push)) {
            want[0] = push[0], want[1] = push[1];
            if (!b.room_logged) {
                b.room_logged = true;
                LOG("[puppet] body %d stands %.2f m from you: drawn %.2f m aside", b.slot,
                    std::sqrt(d[0] * d[0] + d[1] * d[1]), kRoom - std::sqrt(d[0] * d[0] + d[1] * d[1]));
            }
        }
        for (int s = 1; s < b.slot; ++s) {  // the bodies placed before it this frame
            const Body& o = g_bodies[s];
            if (!o.body || o.drawn_frame != g_frame) continue;
            const double e[3] = {at->pos[0] + want[0] - o.drawn[0], at->pos[1] + want[1] - o.drawn[1],
                                 at->pos[2] - o.drawn[2]};
            if (bodies::RoomPush(e, kRoom, side, push)) want[0] += push[0], want[1] += push[1];
        }
    }
    const double dt = b.room_ms ? std::min(0.1, (now - b.room_ms) / 1000.0) : 0.0;
    b.room_ms = now;
    const double k = 1.0 - std::exp(-6.0 * dt);  // about a third of a second to settle
    for (int i = 0; i < 2; ++i) {
        b.room[i] += (want[i] - b.room[i]) * k;
        at->pos[i] += b.room[i];
    }
}

// The local player, 1.5 m to the partner's right (their rot's first row), facing their way, through the same placing
// the body uses (MsgEntityTeleported: the game's own teleport message).
// The guest goes to the host by themselves on connecting, until it has worked once in this game (a reconnect after
// that does not move them; one that dropped before it worked tries again): tried each second until it can (both games out of loading and cutscenes, the host's character there), for up to 5 minutes.
bool g_join_pending = false, g_joined_once = false;
ULONGLONG g_join_next_ms = 0, g_join_until_ms = 0;
const char* g_join_last_why = nullptr;

const char* PartnerName(int slot);

bool InOwnPlace() {
    const auto s = game::ReadGameState();
    return solo::OwnPlace(game::CurrentArea()) || (s.known && solo::FromState(s.lo, s.hi) != solo::Mode::shared);
}

// The local player next to body slot `slot`'s player (their newest pose). `connected`: that player is connected now.
// `side`: metres to their right.
bool GoToPartner(void* local_entity, int slot, bool connected, bool quiet = false, double side = 1.5) {
    const Partner& pt = g_partners[bodies::ValidSlot(slot) ? slot : 1];  // a guest's slot 1: the host
    const char* why = !bodies::ValidSlot(slot) || !connected ? "no partner is connected"
                      : !pt.has_char && !pt.elsewhere         ? "the partner has no character (loading)"
                      : !local_entity || !g_ready || g_loading ? "this game is loading"
                      : g_cutscene                            ? "this game is in a cutscene"
                      : InOwnPlace()                          ? "you are in training or a place of your own"
                      : pt.cutscene                           ? "the partner is in a cutscene"
                      : quiet && pt.elsewhere                 ? "the host is on the other continent (the Go to button takes you)"
                                                              : nullptr;
    if (why) {
        if (!quiet || why != g_join_last_why)
            LOG("[puppet] go to the partner (%s): not now, %s", bodies::ValidSlot(slot) ? PartnerName(slot) : "nobody",
                why);
        g_join_last_why = why;
        return false;
    }
    game::WorldTransform at{};
    const net::Pose& p = pt.last;
    for (int i = 0; i < 9; ++i) at.rot[i] = p.rot[i];
    at.pos[0] = p.pos[0] + side * p.rot[0], at.pos[1] = p.pos[1] + side * p.rot[1], at.pos[2] = p.pos[2] + 0.2;
    game::WorldTransform was{};
    game::GetWorldTransform(local_entity, &was);
    const char* failed = teleport::Go(local_entity, at, p.area);
    LOG("[puppet] go to the partner (%s): from %.1f %.1f %.1f to %.1f %.1f %.1f (%.0f m): %s", PartnerName(slot),
        was.pos[0], was.pos[1], was.pos[2], at.pos[0], at.pos[1], at.pos[2],
        std::sqrt((at.pos[0] - was.pos[0]) * (at.pos[0] - was.pos[0]) + (at.pos[1] - was.pos[1]) * (at.pos[1] - was.pos[1])),
        failed ? failed : pt.elsewhere ? "the game loads their continent" : "ok");
    if (failed && pt.elsewhere) feed::Post("%s", failed);
    return !failed;
}

// "the partner" (slot 1 with one other player, as the two-player log said), else "player N's (slot S)".
const char* PartnerName(int slot) {
    static char buf[bodies::kSlots][48];
    const int player = g_partners[slot].player;
    if (player < 0) std::snprintf(buf[slot], sizeof(buf[slot]), "slot %d's partner", slot);
    else std::snprintf(buf[slot], sizeof(buf[slot]), "%s%d (slot %d)", player == 0 ? "the host, player " : "guest ",
                       player == 0 ? 1 : player, slot);
    return buf[slot];
}

void AutoBody(int slot, ULONGLONG now, void* local_entity, const PartnerIn& pin) {
    Body& b = g_bodies[slot];
    Partner& pt = g_partners[slot];
    const bool connected = pin.connected;
    const net::Pose* partner = pin.pose;
    if (connected != pt.was_connected) {
        pt.player = pin.player;
        LOG("[puppet] %s %s", PartnerName(slot), connected ? "connected: their body comes with their first pose"
                                                            : "gone: their body goes");
        pt.was_connected = connected;
        pt.meshes.clear();
        pt.has_char = false;
        pt.have_boots = false;
        pt.have_gear = false;
        pt.have_suit = false;
        pt.have_cargo = pt.have_backpack = pt.have_dirt = pt.have_worn = false;  // not the previous player's, while the new one's come
        pt.held = false;
        pt.auto_next_ms = 0;
        // The guest no longer goes to the host on joining (the owner, 2026-12-13: "lets disable the join auto
        // teleport"); the co-op window's Go to partner button still does. Set kJoinGoesToHost to bring it back.
        constexpr bool kJoinGoesToHost = false;
        if constexpr (!kJoinGoesToHost) {
        } else if (slot == 1 && connected && !g_joined_once && session::GetStatus().role == CoopRole::guest) {
            g_join_pending = true;
            g_join_next_ms = now + 2000, g_join_until_ms = now + 5 * 60 * 1000;
            g_join_last_why = nullptr;
            LOG("[puppet] joined the host: going to them as soon as both games can");
        }
        if (slot == 1 && !connected) g_join_pending = false;
        // A stand-in (F8) in this slot becomes the real player's body: the same entity, fed from them from now on.
        if (connected && b.body && b.stand_in) {
            LOG("[puppet] body %d was an F8 stand-in: it shows %s now", slot, PartnerName(slot));
            b.stand_in = false, b.source = Source::partner, b.auto_made = true;
            ResetPlayback(b);
            b.partner_anim = {};
            b.partner_anim_mismatch = false;
        }
    }
    if (connected) {
        pt.player = pin.player;
        session::TakePartnerMeshes(pin.player, &pt.meshes);
    }
    if (partner) {
        pt.has_char = (partner->flags & net::Pose::kHasEntity) != 0;
        if (!pt.has_char) pt.backpack.place = {};  // loading, or on another continent: where they put it down counts no more
        if (pt.elsewhere != ((partner->flags & net::Pose::kElsewhere) != 0)) {
            pt.elsewhere = !pt.elsewhere;
            LOG("[area] %s is %s (%u)", PartnerName(slot), pt.elsewhere ? "on another continent: no body here" : "on your continent again", partner->area);
        }
        if (pt.has_char || pt.elsewhere) pt.last = *partner;
    }
    if (!g_ready) {  // this game is loading: made or removed once it is ready
        pt.held = false;  // and back after F9 (2026-12-27: taken off after a trip to the other continent, never seen again)
        return;
    }
    const bool want = connected && pt.has_char && !pt.held;
    if (want == (b.body != nullptr) || now < pt.auto_next_ms) return;
    if (!want && !connected && !b.auto_made) return;  // an F8 body with no partner: left to F9
    if (!want && b.stand_in) return;                   // a stand-in in a slot whose partner is loading: left to F9
    if (!want) {
        LOG("[puppet] auto: removing %s body (%s)", slot == 1 ? "the partner's" : PartnerName(slot),
            !connected ? "the partner left" : pt.held ? "F9" : pt.elsewhere ? "the partner is on another continent" : "the partner is loading");
        Remove(b);
        if (b.body) pt.auto_next_ms = now + kAutoRetryMs;  // not removed: try again later
        return;
    }
    if (!local_entity || b.removing || b.drop_frames >= 0) return;  // loading, or the last body is still going
    if (g_create_gate.Peek(g_frame)) return;  // another body was made this frame: next frame
    LOG("[puppet] auto: making %s body", slot == 1 ? "the partner's" : PartnerName(slot));
    if (!b.player) MakePlayer(b);
    b.stand_in = false, b.source = Source::partner;
    if (b.player) Make(b, local_entity, &pt.last);
    b.auto_made = b.body != nullptr;
    if (!b.body) pt.auto_next_ms = now + kAutoRetryMs;
}

// The co-op window's "Go to partner" and the guest's go-to-the-host on joining, once per frame after AutoBody (each
// slot's newest pose is in). The button's target is a player or the nearest one (bodies::ChooseGoToSlot); the guest's
// own join always goes to the host (slot 1 on a guest: bodies::SlotOfPlayer).
void HandleGoTo(ULONGLONG now, void* local_entity, const PartnerIn (&partners)[bodies::kSlots]) {
    const int target = g_go_to.exchange(kNoGoTo);
    if (target != kNoGoTo) {
        int player[bodies::kSlots];
        bool ready[bodies::kSlots] = {};
        double dist2[bodies::kSlots] = {};
        game::WorldTransform me{};
        const bool have_me = local_entity && game::GetWorldTransform(local_entity, &me);
        char list[192] = "";
        int len = 0;
        for (int s = 0; s < bodies::kSlots; ++s) {
            player[s] = s && partners[s].connected ? partners[s].player : -1;
            if (!s || player[s] < 0) continue;
            const Partner& pt = g_partners[s];
            ready[s] = (pt.has_char || pt.elsewhere) && !pt.cutscene;
            const double dx = pt.last.pos[0] - me.pos[0], dy = pt.last.pos[1] - me.pos[1], dz = pt.last.pos[2] - me.pos[2];
            dist2[s] = !have_me ? 0.0 : dx * dx + dy * dy + dz * dz + (pt.elsewhere ? 1e12 : 0.0);  // same map first
            if (len < 150)
                len += std::snprintf(list + len, sizeof(list) - static_cast<std::size_t>(len), "%s%s %s%.0f m",
                                     len ? "; " : "", PartnerName(s), ready[s] ? "" : "(not ready) ", std::sqrt(dist2[s]));
        }
        const int slot = bodies::ChooseGoToSlot(target, player, ready, dist2);
        LOG("[puppet] go to: asked for %s%s%s; players: %s", target == bodies::kGoNearest ? "the nearest player" : "player ",
            target == bodies::kGoNearest ? "" : target == 0 ? "0 (the host)" : std::to_string(target).c_str(),
            slot ? "" : " (nobody there)", len ? list : "none");
        g_join_pending = false;
        if (GoToPartner(local_entity, slot, slot && partners[slot].connected)) g_joined_once = true;
    }
    // The copy of the host's world puts you where the host stood when it was saved: inside them (the owner, 2026-12-28). Once per
    // arrival, only while you share the spot: each guest gets a place of its own beside them.
    static bool s_here = false;
    static ULONGLONG s_aside_until = 0, s_aside_next = 0;
    if (const bool here = visit::Here(); here != s_here) s_here = here, s_aside_until = here ? now + 60000 : 0;
    if (s_aside_until && now >= s_aside_next) {
        s_aside_next = now + 250;
        const Partner& host = g_partners[1];
        game::WorldTransform me{};
        if (now > s_aside_until || game::PrivateRoom(game::ReadGameState())) {
            s_aside_until = 0;
        } else if (host.has_char && local_entity && game::GetWorldTransform(local_entity, &me)) {
            if (!bodies::SameSpot(me.pos, host.last.pos) ||
                GoToPartner(local_entity, 1, partners[1].connected, true, bodies::JoinSide(session::MyPlayer())))
                s_aside_until = 0;
        }
    }
    // The same after any load: every game puts its own player on the same spot.
    static bool s_loading = false;
    static ULONGLONG s_loaded_ms = 0, s_try_ms = 0, s_check_ms = 0;
    static game::WorldTransform s_landed{};
    static bool s_have_landed = false;
    if (g_loading != s_loading) s_loading = g_loading, s_loaded_ms = g_loading ? 0 : now, s_have_landed = false;
    game::WorldTransform me{};
    const Partner& host = g_partners[1];
    if ((s_loaded_ms || s_check_ms) && session::MyPlayer() > 0 && local_entity && !g_loading && !g_cutscene && host.has_char &&
        game::GetWorldTransform(local_entity, &me)) {
        const auto apart = [&](const auto& p) { return std::hypot(me.pos[0] - p[0], me.pos[1] - p[1], me.pos[2] - p[2]); };
        if (!std::exchange(s_have_landed, true)) s_landed = me;
        if (s_loaded_ms && !bodies::StillLanding(apart(s_landed.pos), now - s_loaded_ms)) s_loaded_ms = 0;
        if (s_loaded_ms && now >= s_try_ms && bodies::SameSpot(me.pos, host.last.pos)) {
            s_try_ms = now + 250;
            if (GoToPartner(local_entity, 1, partners[1].connected, true, bodies::JoinSide(session::MyPlayer()))) s_loaded_ms = 0, s_check_ms = now + 1500;
        }
        if (s_check_ms && now >= s_check_ms) {
            s_check_ms = 0;
            selfcheck::Auto("load-beside", apart(host.last.pos) >= 1.0, "after a load on the host's spot: now %.1f m from them", apart(host.last.pos));
        }
    }
    if (g_join_pending && now >= g_join_next_ms) {
        g_join_next_ms = now + 1000;
        if (GoToPartner(local_entity, 1, partners[1].connected, true)) g_join_pending = false, g_joined_once = true;
        else if (now >= g_join_until_ms) {
            g_join_pending = false;
            LOG("[puppet] joined the host: gave up going to them after 5 minutes (the Go to partner button still works)");
        }
    }
}

// A load with a body around: what the load still waits for, at its start and every 5 s (the endless loading
// screens, 2026-12-09: the body's DSPlayerEntity.MsgEntityPreparing kept byte 0x619B9CF set, now muted in mute.cpp).
// Reads only: the bodies are not touched during a load.
void LogBodyLoad(ULONGLONG now) {
    if (!g_loading || !CountBodies()) {
        g_load_logged = false;
        return;
    }
    if (g_load_logged && now - g_load_log_ms < 5000) return;
    if (!g_load_logged) g_load_began_ms = now;
    probe::LogLoadGates(g_load_logged ? "still loading" : "a load with the body");
    if (g_load_logged)
        LOG("[puppet] the load has lasted %llu s with %d bod%s", (now - g_load_began_ms) / 1000, CountBodies(),
            CountBodies() == 1 ? "y" : "ies");
    g_load_logged = true;
    g_load_log_ms = now;
}

// Drops every reference to the body without touching it: the game has removed it (or is about to free it).
void ForgetBody(Body& b) {
    const game::BodySlotScope scope(b.slot);
    game::ForgetWeapons(false);
    game::ForgetShownCargo(false);  // the game removed it with copies on it: back to the pool
    game::SetBodyMover(b.slot, nullptr);  // or the mover hook would keep matching a freed (later reused) address
    game::ForgetMirror();
    game::ForgetLook();
    game::ForgetDirt();
    game::IgnoreTriggersFor(b.slot, nullptr);
    game::RegisterBody(b.slot, nullptr);
    b.body = nullptr;
    b.made_order = 0;
    b.hidden_parts.clear();
    b.room_hidden.clear();
    b.baggage.clear();
    ResetPlayback(b);
    b.solid = b.walk_through = false;
    b.partner_anim = {};
    b.partner_anim_mismatch = false;
    if (!CountBodies()) g_trail.clear();
}

// The game removes a body itself when the world around it goes (a save reload, a region change): its removal sends
// MsgPrepareForRemoval, which unbinds our Player (as for F9, WatchRemoval). Checked first thing every frame, before
// anything reads or writes the body.
void ForgetIfGameRemoved(Body& b) {
    if (!b.body) return;
    void* bound = Field(b.player, 0x48);
    if (bound == b.body) return;
    LOG("[puppet] the game removed body %d %p itself (our Player's entity now %p): forgotten, not touched again; "
        "what it dropped is deleted", b.slot, b.body, bound);
    ForgetBody(b);
    char when[64];
    std::snprintf(when, sizeof(when), "after the game removed body %d", b.slot);
    game::LogMarkerCategories(when);
    if (b.drop_frames < 0) b.drop_frames = 0;  // its removal handlers recorded its drops (DeleteDrops)
}

// Watches the local player's entity: a new one (or none) means a load, fast travel or reload.
void WatchLocalPlayer(ULONGLONG now, void* local) {
    if (local != g_local_seen) {
        if (g_local_seen)
            LOG("[puppet] your character %s (a load, fast travel or reload?)%s", local ? "was replaced" : "is gone",
                CountBodies() ? ": the bodies are left alone until the world is ready" : "");
        g_local_seen = local;
        g_local_since = now;
        g_ready = false;
        g_trail.clear();
        for (int s = 1; s <= kMaxBodies; ++s) {
            Body& b = g_bodies[s];
            b.since_load = b.body != nullptr;
            ResetPlayback(b);
            b.solid = false;  // its capsule settings are made relative to yours: again with the new one
            if (b.removing || b.drop_frames >= 0)  // only the body's own drops are deleted, each checked: carried on
                LOG("[puppet] a load began while body %d was being removed: its drops are still deleted", s);
        }
    }
    // A load with the same entity (fast travel, a skipped cutscene, a reload) and cutscenes: from the game's state.
    const game::GameState gs = game::ReadGameState();
    if (gs.loading != g_loading || gs.cutscene != g_cutscene)
        LOG("[puppet] game state: %s%s (state bits %llX %llX)", gs.loading ? "loading" : "not loading",
            gs.cutscene ? ", cutscene" : "", static_cast<unsigned long long>(gs.lo),
            static_cast<unsigned long long>(gs.hi));
    g_loading = gs.loading, g_cutscene = gs.cutscene;
    if (gs.loading) {
        if (g_ready) {
            if (CountBodies()) LOG("[puppet] a load began: the bodies are left alone until the world is ready");
            g_trail.clear();
            for (int s = 1; s <= kMaxBodies; ++s) {
                Body& b = g_bodies[s];
                b.since_load = b.body != nullptr;
                ResetPlayback(b);
                if (b.removing || b.drop_frames >= 0)
                    LOG("[puppet] a load began while body %d was being removed: its drops are still deleted", s);
            }
        }
        g_ready = false;
        g_local_since = now;
    }
    if (!g_ready && local && now - g_local_since >= kSettleMs) {
        g_ready = true;
        for (int s = 1; s <= kMaxBodies; ++s) {
            Body& b = g_bodies[s];
            if (b.since_load)
                LOG("[puppet] the world is ready again; body %d %s", s, b.body ? "is still there: kept" : "went with the load");
            b.since_load = false;
        }
    }
}

// What this frame's body work needs from the partner and the game (one frame's inputs, shared by every body).
struct FrameIn {
    ULONGLONG now;
    void* local;
    const PartnerIn* partners;  // [slot], 1..3
    bool host, guest;
    int my_player;  // 1-based (1 the host), for the suit colours
    bool tinted;    // TintOwnSuit done this frame (once, by the first body that gets there)
};

// One body's frame: everything the two-player Tick did for its one body after "is there a body", in this body's
// slot. Game thread.
void* PartResource(void* e) {
    void* node = Field(e, 0x68);
    void* entry = node ? Field(node, 0) : nullptr;
    return entry ? Field(entry, 0x20) : nullptr;
}

// Issue #36: a copy gets every worn part of its player it lacks. The census showed the body already has a part from
// the same resource for nearly everything you wear; what it lacks is the cap, glasses/mask, gloves (slots 11-13), and
// the Strand's rope and belt piece (37e755d). The parts come as a net::Worn set, by resource GUID: yours (ReadWorn,
// frame.cpp, every 100 ms) for a test copy following you, or the partner's worn-parts message. Each is made from the
// resource with that GUID (the factory at the body, then SetParent, the way the game hangs covers); a rigid one is
// pinned to the helper its player's part uses (the attach mover's helper, second helper and offset); it shows when
// theirs shows, and a glove glows as theirs does.
void* FindComponentSafe(void* e, const char* name) { return e ? game::FindComponent(e, name) : nullptr; }

// Plain Entity only. 79aef94 crashed twice (17:24:23, 17:25:17) making a DSWeaponEntity from its resource:
// entity_create faulted at DS2.exe+0x11A360A writing 0xE8 (the weapon needs its own creation path, weapon_create_by_id,
// as the guns use). It also made a gun the body would get a moment later: so nothing is made in the body's first 3 s.
// eb5732d crashed the same way (17:31:38) right after the owner picked up cargo: carried cargo hangs on you as a
// plain Entity too, and a cargo entity cannot be made from its resource either. Worn things are skinned models and
// carry no baggage component: both are required now.
bool WornCandidate(void* part) {
    if (std::strcmp(game::ClassName(part), ".?AVEntity@@") != 0) return false;
    void* model = Field(part, 0xC8);
    if (!model || !game::IsClass(model, "SkinnedModel")) return false;
    for (const char* c : {"DSRealizedBaggageComponent", "DSBaggageMeshControlComponent", "DSBaggageCarrierComponent",
                          "DSBaggageOutlineControlComponent"})
        if (game::FindComponent(part, c)) return false;
    return true;
}

bool ResourceGuid(void* res, std::array<std::uint8_t, 16>* out) {
    return res && game::ReadMemory(static_cast<char*>(res) + 0x10, out->data(), 16);
}

std::string GuidText(const std::array<std::uint8_t, 16>& g) {
    std::uint64_t q[2];
    std::memcpy(q, g.data(), 16);
    char buf[40];
    std::snprintf(buf, sizeof(buf), "%016llX%016llX", static_cast<unsigned long long>(q[0]), static_cast<unsigned long long>(q[1]));
    return buf;
}

// A live resource with that GUID among the parts of `a` and `b` (either may be null): the only resources known to be
// loaded and kept alive here. Step 3 of the plan (docs/re/equipment-replication-plan.md) is the game's own lookup.
void* FindLoadedResource(const std::array<std::uint8_t, 16>& guid, void* a, void* b) {
    for (void* root : {a, b}) {
        if (!root) continue;
        std::vector<void*> parts;
        CollectChildren(root, 0, parts);
        for (void* p : parts) {
            if (!WornCandidate(p)) continue;  // never a cargo or weapon entity's resource (both crashed the factory)
            void* res = PartResource(p);
            std::array<std::uint8_t, 16> g{};
            if (ResourceGuid(res, &g) && g == guid) return res;
        }
    }
    return nullptr;
}

void PinLike(Body::Worn& w, const net::WornPart& p, void* body, int slot, int& logs) {
    if (!(p.flags & net::WornPart::kPinned)) return;
    constexpr std::uint8_t kPinFlags = net::WornPart::kPinned | net::WornPart::kHelper2 | net::WornPart::kOffset;
    if (w.pinned && (w.pin.flags & kPinFlags) == (p.flags & kPinFlags) && w.pin.helper == p.helper &&
        (!(p.flags & net::WornPart::kHelper2) || w.pin.helper2 == p.helper2) &&
        (!(p.flags & net::WornPart::kOffset) || std::memcmp(w.pin.offset.data(), p.offset.data(), 64) == 0))
        return;  // pinned with these already
    static const std::uint8_t kNone[16] = {};
    static const float kIdentity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    const bool ok = game::AttachToHelper(w.part, p.helper.data(), body,
                                         p.flags & net::WornPart::kHelper2 ? static_cast<const void*>(p.helper2.data()) : kNone,
                                         p.flags & net::WornPart::kOffset ? p.offset.data() : kIdentity);
    w.pinned = true;
    w.pin = p;
    if (logs++ < 60) LOG("[puppet] body %d: part %s pinned to a helper of the body (%s)", slot, GuidText(p.guid).c_str(), ok ? "ok" : "FAILED");
}

bool SendNotify(void* entity, std::uint32_t id, const void* data) {
    alignas(16) char m[0x40] = {};
    *reinterpret_cast<void**>(m) = game::Get().ds_notify_vtable;
    *reinterpret_cast<std::uint32_t*>(m + 0x10) = id;
    std::memcpy(m + 0x18, data, 16);
    __try {
        reinterpret_cast<void(__fastcall*)(void*, void*, int)>(game::Get().entity_send_msg)(entity, m, 0);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

float ItemColour(void* inventory, std::uint8_t item) {
    __try {
        return reinterpret_cast<float(__fastcall*)(void*, std::uint8_t)>(game::Get().item_colour)(inventory, item);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1.0f;
    }
}

// Your hat's or glasses' look, from your equipment manager and inventory (docs/re/worn-looks.md, 3).
bool ReadItemLook(void* me, void* part, net::ItemLook* out) {
    const bool hat = part == game::EquipmentEntity(me, 11);
    if (!hat && part != game::EquipmentEntity(me, 12)) return false;
    char* eqm = static_cast<char*>(FindComponentSafe(me, "DSPlayerEquipmentManageComponent"));
    char* inv = static_cast<char*>(Field(me, 0x56D0));
    std::uint8_t worn[6] = {};  // +0xC83 hat turned, +0xC84 hat, +0xC88 glasses
    std::uint8_t lens[2] = {};  // Sam's sunglasses, the Ludens mask
    if (!eqm || !inv || !game::Get().item_colour || !game::ReadMemory(eqm + 0xC83, worn, 6) || !game::ReadMemory(inv + 0x16CE0, lens, 2))
        return false;
    net::ItemLook look;
    look.item = hat ? worn[1] : worn[5];
    if (hat) look.turned = worn[0] != 0, look.glasses = worn[5];
    else if (look.item == 0x3D) look.lens = lens[0];
    else if (look.item == 0x3C) look.lens = lens[1];
    const float colour = ItemColour(inv, look.item);
    if (!(colour >= 0.0f && colour <= 31.0f)) return false;
    look.colour = static_cast<std::uint8_t>(colour);
    if (!look.Valid()) return false;
    *out = look;
    return true;
}

// Tells a made hat or glasses what it is and its colours, as the game tells its own (makers 0xF64200, 0xF64920). Only once
// it hangs on a helper: the hat's handler changes its helper mover and does not check that there is one.
void TellLook(Body::Worn& w, const net::WornPart& p, void* body, int slot, int& logs) {
    if (!(p.flags & net::WornPart::kLook) || w.told == p.look || !w.pinned) return;
    void* mover = Field(w.part, 0xC0);
    if (!game::Get().ds_notify_vtable || !game::Get().entity_send_msg || !mover ||
        !std::strstr(game::ClassName(mover), "AttachToHelperMover"))
        return;
    const net::ItemLook& k = p.look;
    const bool hat = net::ItemLook::Hat(k.item);
    char* part = static_cast<char*>(FindComponentSafe(w.part, hat ? "DSPlayerCapComponent" : "DSPlayerGlassesComponent"));
    if (!part) return;
    w.told = k;
    struct Colour { std::uint32_t name, zero; float value; std::uint32_t zero2; };  // as the game sends it (0xF64739)
    bool ok;
    if (hat) {
        std::uint8_t suit = 0;
        if (char* streaming = static_cast<char*>(Field(body, 0x5700))) game::ReadMemory(streaming + 0x6C, &suit, 1);
        const float what[4] = {float(suit), float(k.item), float(k.turned), float(k.glasses)};
        const Colour colour{0x0C9BBD67, 0, float(k.colour), 0};
        ok = SendNotify(w.part, 0x0C19EBF8, what) && SendNotify(w.part, 0x24090A69, &colour);
        // Its place stays the player's own: the handler has just set the hat's usual helper.
        w.pinned = false;
        PinLike(w, p, body, slot, logs);
    } else {
        struct { float colour; std::uint32_t zero; std::uint8_t lens, pad[7]; } what{float(k.colour), 0, k.lens, {}};
        static_assert(sizeof(what) == 16);
        ok = SendNotify(w.part, 0x2D79C217, &what);
    }
    std::uint8_t has = 0;  // the hat's component keeps what it was given: the proof that it took it
    float colour = -1;
    if (hat) game::ReadMemory(part + 0x50, &has, 1), game::ReadMemory(part + 0x9C, &colour, 4);
    if (logs++ < 60) {
        if (hat)
            LOG("[look] body %d: hat %u, colour %u, turned %u, with glasses %u: %s (it now has hat %u, colour %.0f)", slot, k.item, k.colour,
                k.turned, k.glasses, ok && has == k.item && colour == float(k.colour) ? "taken" : "NOT taken", has, colour);
        else
            LOG("[look] body %d: glasses %u, colour %u, lens %u: %s", slot, k.item, k.colour, k.lens, ok ? "sent" : "FAILED");
    }
}

void WearSet(Body& b, const net::Worn& set, void* me) {
    static int s_logs = 0;
    const ULONGLONG now = GetTickCount64();
    // Another suit is another skeleton: parts pinned before it are pinned again, now and once it has settled (a cap
    // pinned to the suit floated over the room clothes).
    void* const model = Field(Field(b.body, 0xC8), 0x30);
    const auto suit = static_cast<std::uint8_t>(g_partners[b.slot].have_suit ? g_partners[b.slot].suit.suit : 0);
    if (model != b.pin_model || suit != b.pin_suit || (b.pin_again_ms && now >= b.pin_again_ms)) {
        b.pin_again_ms = model != b.pin_model || suit != b.pin_suit ? now + 1500 : 0;
        b.pin_model = model, b.pin_suit = suit;
        for (Body::Worn& w : b.worn) w.pinned = false, w.told = {};
    }
    if (b.worn_body != b.body) b.worn.clear(), b.worn_body = b.body, b.worn_scan_ms = 0, b.worn_missing.clear();
    // A scene that starts or ends holds Lou and the straps, the copies' too, and lets files go: a part removed and its file asked for as a scene
    // was skipped crashed the game (public #66, 2026-12-30). The body is hidden meanwhile anyway.
    const bool quiet = b.worn_quiet_ms && now - b.worn_quiet_ms < 3000;
    if (b.worn_quiet && !quiet) selfcheck::Auto("scene-parts", true, "body %d: 3 s after a scene or load, its parts are looked at again", b.slot);
    b.worn_quiet = quiet;
    if (!quiet && now - b.worn_scan_ms >= 500 && now - b.made_ms >= 3000) {  // what the set has that the body lacks: made, or removed
        b.worn_scan_ms = now;
        std::vector<std::array<std::uint8_t, 16>> body_has;  // the body's own parts (not ours), by resource GUID
        {
            std::vector<void*> theirs;
            CollectChildren(b.body, 0, theirs);
            for (void* t : theirs) {
                bool ours = false;
                for (const Body::Worn& w : b.worn) ours |= w.part == t;
                std::array<std::uint8_t, 16> g{};
                if (!ours && ResourceGuid(PartResource(t), &g)) body_has.push_back(g);
            }
        }
        std::vector<const net::WornPart*> want;
        for (const net::WornPart& p : set.parts)
            if (!p.Held() && !p.Character() && std::find(body_has.begin(), body_has.end(), p.guid) == body_has.end() && want.size() < 16)
                want.push_back(&p);
        for (std::size_t i = b.worn.size(); i-- > 0;) {
            bool still = false;
            for (const net::WornPart* p : want) still |= p->guid == b.worn[i].guid;
            if (!still) {
                if (b.worn[i].part) game::RemoveEntity(b.worn[i].part, false);
                b.worn.erase(b.worn.begin() + static_cast<std::ptrdiff_t>(i));
            }
        }
        for (const net::WornPart* p : want) {
            bool have = false;
            for (const Body::Worn& w : b.worn) have |= w.guid == p->guid;
            if (have) continue;
            void* res = FindLoadedResource(p->guid, me, b.body);
            // Not on you or the body: from the file of the wearable parts (cosmetics showed only when both wore the same one,
            // the owner, 2026-12-22), asked for once and found over a few frames.
            bool failed = false;
            if (!res && me) res = ::ds2coop::castload::PartResource(me, p->guid, &failed);
            if (!res) {
                if (std::find(b.worn_missing.begin(), b.worn_missing.end(), p->guid) == b.worn_missing.end()) {
                    b.worn_missing.push_back(p->guid);
                    if (s_logs++ < 60)
                        LOG("[puppet] body %d: part %s is not loaded in this game: loading it from the parts file", b.slot,
                            GuidText(p->guid).c_str());
                }
                if (failed && s_logs < 60) ++s_logs, LOG("[puppet] body %d: part %s could not be loaded: not shown", b.slot, GuidText(p->guid).c_str());
                continue;
            }
            game::WorldTransform at;
            if (!game::GetWorldTransform(b.body, &at)) break;
            if (s_logs < 60) LOG("[puppet] body %d: making part %s", b.slot, GuidText(p->guid).c_str());  // before: a crash names it
            Body::Worn w;
            w.res = res;
            w.guid = p->guid;
            {
                game::PlayerSlots slots;  // a part's init can claim your player's slots (the held item, 2026-12-14)
                game::SavePlayerSlots(&slots);
                w.part = game::CreateEntity(res, at);
                game::RestorePlayerSlots(slots, "when a worn part was made for it");
            }
            const bool hung = w.part && game::SetEntityParent(w.part, b.body);
            if (s_logs++ < 60)
                LOG("[puppet] body %d wears part %s: %p, %s", b.slot, GuidText(p->guid).c_str(), w.part, hung ? "hung on the body" : "NOT hung");
            if (w.part) b.worn.push_back(w);
        }
    }
    if (static ULONGLONG s_lou_ms = 0; kDevTools && g_cutscene && now - s_lou_ms >= 5000) {  // a scene moved her differently in one game (2026-12-30)
        constexpr std::array<std::uint8_t, 16> kLou{0x1F, 0x98, 0xC3, 0x1A, 0x3E, 0xF4, 0x4D, 0x15, 0x92, 0x56, 0xE9, 0x41, 0xE8, 0x77, 0x7F, 0x81};  // GuidText 154DF43E...
        s_lou_ms = now;
        const auto tell = [&](void* lou, const char* whose) {
            game::WorldTransform t{};
            std::uint64_t flags = 0;
            if (!lou || !game::GetWorldTransform(lou, &t) || !game::ReadMemory(static_cast<char*>(lou) + 0x98, &flags, 8)) return;
            void* on = Field(lou, 0x80);
            LOG("[puppet] Lou in the scene, %s %p: at %.2f %.2f %.2f, on %s, flags %llX", whose, lou, t.pos[0], t.pos[1], t.pos[2],
                on == me ? "you" : on == b.body ? "the body" : on ? "something else" : "nothing", static_cast<unsigned long long>(flags));
        };
        std::vector<void*> mine;
        CollectChildren(me, 0, mine);
        for (void* p : mine)
            if (std::array<std::uint8_t, 16> g{}; ResourceGuid(PartResource(p), &g) && g == kLou) tell(p, "yours");
        for (const Body::Worn& w : b.worn)
            if (w.guid == kLou) tell(w.part, "the body's");
    }
    for (Body::Worn& w : b.worn) {  // every frame: pinned where theirs is, shown when theirs is, glowing as theirs does
        const net::WornPart* p = nullptr;
        for (const net::WornPart& q : set.parts) if (q.guid == w.guid) { p = &q; break; }
        if (!w.part || !p) continue;
        // Your equipment manager takes a new BB part as your held item and hangs it on you (GuardEquipment puts only the
        // manager back): all three Lou sat on the host (the owner, 2026-12-19). Hung on the body again.
        if (void* on = Field(w.part, 0x80); on != b.body) {
            const bool ok = game::SetEntityParent(w.part, b.body);
            w.pinned = false;
            if (s_logs++ < 60)
                LOG("[puppet] body %d: part %s hung on %p (%s), not the body: hung back (%s)", b.slot,
                    GuidText(w.guid).c_str(), on, on == me ? "you" : "other", ok ? "ok" : "FAILED");
        }
        PinLike(w, *p, b.body, b.slot, s_logs);
        static int s_look_logs = 0;
        TellLook(w, *p, b.body, b.slot, s_look_logs);
        std::uint64_t our_flags = 0;
        game::ReadMemory(static_cast<char*>(w.part) + 0x98, &our_flags, 8);
        const bool visible = (p->flags & net::WornPart::kVisible) != 0;
        if (visible != ((our_flags & 2) != 0)) game::SetEntityVisible(w.part, visible);
        // The glove's glow: its component copies a target block (+0x80..+0xAF) into what it shows (+0x50..+0x7F)
        // every frame; only the muted equipment manager writes the target (docs/re/gear-lights.md).
        void* our_glove = p->flags & net::WornPart::kGlow ? FindComponentSafe(w.part, "DSPlayerGloveComponent") : nullptr;
        if (our_glove) {
            auto* lock = reinterpret_cast<CRITICAL_SECTION*>(static_cast<char*>(w.part) + 0x2A8);
            EnterCriticalSection(lock);
            // Not the block's +0x08: it is the item def, a pointer in the partner's game. The update copies +0x88 to
            // +0x58 and reads it (0xF3A5D0), which crashed both games at DS2.exe+0xF3A5E6 (2026-12-17, issue #95).
            // The body's glove keeps its own (0 on a made part: that step is skipped).
            std::memcpy(static_cast<char*>(our_glove) + 0x80, p->glow.data(), 0x08);
            std::memcpy(static_cast<char*>(our_glove) + 0x90, p->glow.data() + 0x10, 0x10);
            std::memcpy(static_cast<char*>(our_glove) + 0xA0, p->glow.data() + 0x20, 0x10);  // the colour last, as the game does
            LeaveCriticalSection(lock);
        }
    }
    // The body's own canteen hangs where its player's does (the hip, or the hand while drinking): only whether it shows
    // was copied.
    if (void* c = game::EquipmentEntity(b.body, 4); c && c != game::EquipmentEntity(me, 4)) {
        if (b.canteen.part != c) b.canteen = {}, b.canteen.part = c, ResourceGuid(PartResource(c), &b.canteen.guid);
        for (const net::WornPart& p : set.parts)
            if (p.guid == b.canteen.guid) PinLike(b.canteen, p, b.body, b.slot, s_logs);
    }
    // Cargo in the hands: the game hangs a player's on its hand in the player's own code, muted on a body, so a copy's
    // stood where it was made. Display copies only: a host's real piece must leave with no parent when it is put down.
    if (std::any_of(set.parts.begin(), set.parts.end(), [](const net::WornPart& p) { return p.Held(); })) {
        std::vector<std::pair<std::uint8_t, void*>> held;
        game::HeldEntities(b.body, true, &held);
        std::vector<Body::Worn> now_held;
        std::uint8_t n[2] = {};
        for (const auto& [slot, e] : held) {
            Body::Worn w;
            for (const Body::Worn& old : b.held)
                if (old.part == e && Field(e, 0x80) == b.body) w = old;
            w.part = e;
            w.guid = net::WornPart::HeldId(slot, n[slot - 8]++);
            for (const net::WornPart& p : set.parts)
                if (p.guid == w.guid) PinLike(w, p, b.body, b.slot, s_logs);
            now_held.push_back(w);
        }
        b.held.swap(now_held);
    } else {
        b.held.clear();
    }
}

// Hat hair and pieces hidden inside a part (docs/re/hair-and-hidden-parts.md). A model's meshes are switched one by
// one through its art-parts controllers (entity+0xD8 -> +0x58, 0x30 each; +0x08 the entity whose model it is, +0x28
// the mesh, +0x2C asked on, +0x2E only its shadow). The game's player model control (0xEB8A70) does it for the player only, so
// a copy kept every mesh on: hair through a hat. Each of `me`'s entities (itself and its parts) is paired with one of
// the body's made from the same art resource, and the body's controllers are asked what ours are asked.
int ControllerCount(void* art, void* owner) {
    void* res = Field(art, 0x30);
    std::int32_t n = 0;
    if (!res || !game::ReadMemory(static_cast<char*>(res) + 0x88, &n, 4) || n <= 0 || n > 2048) return 0;
    return Field(art, 0x48) == owner && Field(art, 0x58) ? n : 0;
}

// #82. Resolve controllers from the local entity every time. A peer can describe a
// switch on a matching model, never supply a controller pointer or a mesh index.
struct MeshView {
    void* entity;
    char* controllers;
    net::MeshModel model;
};

std::vector<MeshView> MeshViews(void* root, const std::vector<void*>& parts) {
    std::vector<MeshView> views;
    auto add = [&](void* p) {
        void* art = Field(p, 0xD8);
        const int n = ControllerCount(art, p);
        if (!n) return;
        MeshView v{p, static_cast<char*>(Field(art, 0x58)), {}};
        if (!v.controllers || !ResourceGuid(Field(art, 0x30), &v.model.art) ||
            v.model.art == decltype(v.model.art){}) return;
        v.model.root = p == root;
        v.model.switches.resize(n);
        // Identical repeated parts have no stable cross-game ordering. Skip both.
        for (auto& old : views) {
            if (!old.model.SameModel(v.model)) continue;
            old.controllers = nullptr;
            return;
        }
        views.push_back(std::move(v));
    };
    add(root);
    for (void* p : parts)
        if (Field(p, 0x80) == root && WornCandidate(p)) add(p);
    return views;
}

void SampleMeshes(void* me, const std::vector<void*>& parts, net::MeshSet& out) {
    out.clear();
    if (game::FirstPersonView(me) != game::EyeView::none) return;  // your own screen leaves your head or body out then: the others keep what they last had
    for (auto& v : MeshViews(me, parts)) {
        if (!v.controllers) continue;
        bool any = false;
        for (std::size_t i = 0; i < v.model.switches.size(); ++i) {
            char* c = v.controllers + 0x30 * i;
            std::uint8_t state[3]{};
            if (Field(c, 8) != v.entity || !game::ReadMemory(c + 0x2C, state, 3)) continue;
            v.model.switches[i] = static_cast<std::uint8_t>(4 | (state[0] ? 1 : 0) | (state[2] ? 2 : 0));
            any = true;
        }
        if (any) out.push_back(std::move(v.model));
        if (out.size() == net::kMaxMeshModels) break;
    }
}

void ApplyPartnerMeshes(Body& b, const net::MeshSet& meshes, ULONGLONG now) {
    if (meshes.empty() || !game::Get().art_controller_visible || now - b.mesh_sync_ms < 200) return;
    b.mesh_sync_ms = now;
    std::vector<void*> parts;
    if (!CollectChildren(b.body, 0, parts)) return;
    const auto views = MeshViews(b.body, parts);
    int paired = 0, changed = 0;
    for (const auto& model : meshes) {
        for (const auto& v : views) {
            if (!v.controllers || !v.model.SameModel(model)) continue;
            ++paired;
            for (std::size_t i = 0; i < model.switches.size(); ++i) {
                const auto bits = model.switches[i];
                char* c = v.controllers + 0x30 * i;
                std::uint8_t state[3]{};
                if (!bits || Field(c, 8) != v.entity || !game::ReadMemory(c + 0x2C, state, 3)) continue;
                if (!!state[0] != !!(bits & 1)) changed += game::SetArtControllerVisible(c, (bits & 1) != 0);
                if (!!state[2] != !!(bits & 2)) changed += game::SetArtControllerShadowOnly(c, (bits & 2) != 0);
            }
            break;
        }
    }
    static int logs = 0;
    if (logs < 60 && (changed || logs < 6)) {
        ++logs;
        LOG("[puppet] body %d partner meshes: matched %d/%zu models, %d changes", b.slot, paired, meshes.size(), changed);
    }
}

void SyncMeshSwitches(Body& b, void* me, ULONGLONG now) {
    if (!me || !game::Get().art_controller_visible || now - b.mesh_sync_ms < 200 || game::FirstPersonView(me) != game::EyeView::none) return;
    b.mesh_sync_ms = now;
    std::vector<void*> mine{me}, theirs{b.body};
    CollectChildren(me, 0, mine);
    CollectChildren(b.body, 0, theirs);
    std::vector<bool> used(theirs.size(), false);
    int changed = 0, paired = 0;
    void* first_res = nullptr;
    int first_index = -1;
    for (void* m : mine) {
        void* art_m = Field(m, 0xD8);
        const int n = ControllerCount(art_m, m);
        if (!n) continue;
        void* res = Field(art_m, 0x30);
        for (std::size_t j = 0; j < theirs.size(); ++j) {
            void* t = theirs[j];
            void* art_t = used[j] ? nullptr : Field(t, 0xD8);
            if (!art_t || Field(art_t, 0x30) != res || ControllerCount(art_t, t) != n) continue;
            used[j] = true;
            ++paired;
            char* cm = static_cast<char*>(Field(art_m, 0x58));
            char* ct = static_cast<char*>(Field(art_t, 0x58));
            for (int i = 0; i < n; ++i) {
                std::uint8_t a[3] = {}, z[3] = {};  // +0x2C asked, +0x2D shown, +0x2E only its shadow
                if (!game::ReadMemory(cm + i * 0x30 + 0x2C, a, 3) || !game::ReadMemory(ct + i * 0x30 + 0x2C, z, 3)) break;
                if (Field(ct + i * 0x30, 0x08) != t) continue;  // a controller of another entity's model: not ours to set
                bool did = false;
                if ((a[0] != 0) != (z[0] != 0)) did |= game::SetArtControllerVisible(ct + i * 0x30, a[0] != 0);
                if ((a[2] != 0) != (z[2] != 0)) did |= game::SetArtControllerShadowOnly(ct + i * 0x30, a[2] != 0);
                if (did && !changed++) first_res = res, first_index = i;
            }
            break;
        }
    }
    static int s_logs = 0;
    if (changed && s_logs < 60) {
        ++s_logs;
        std::array<std::uint8_t, 16> g{};
        ResourceGuid(first_res, &g);
        LOG("[puppet] body %d: %d mesh switch(es) set like yours on %d paired part(s) (first: resource %s, mesh %d)",
            b.slot, changed, paired, GuidText(g).c_str(), first_index);
    }
}

// The body of a player who sits in a vehicle is put on their chair: their own place comes later than the vehicle here has moved. It
// is not solid then: it stood in the way of the camera, and beside you on the truck (the owner, 2026-12-28).
bool SitBody(Body& b, const net::Pose& shown, void* local, game::WorldTransform* at) {
    void* const vehicle = shown.flags & net::Pose::kSeated ? vehicleprobe::DrivenNear(shown.pos) : nullptr;
    game::SeatBody(b.slot, vehicle, local, shown.seat);
    if (vehicle) {
        game::UpdateAfter(vehicle, b.body), game::UpdateAfter(local, b.body);
        game::SeatPlace(b.slot, at);
        b.room[0] = b.room[1] = 0;
    }
    if (vehicle && !b.walk_through) {
        b.walk_through = game::SetEntityCollision(b.body, false);
        LOG("[puppet] body %d sits on a vehicle at %.2f %.2f %.2f (right, forward, up), solid %d", b.slot, shown.seat.at[0], shown.seat.at[1], shown.seat.at[2],
            game::EntityCollision(b.body));
    } else if (!vehicle && b.walk_through) {
        game::WorldTransform me{};
        if (local && game::GetWorldTransform(local, &me) && std::hypot(at->pos[0] - me.pos[0], at->pos[1] - me.pos[1], at->pos[2] - me.pos[2]) < 1) return false;  // inside you: it would shove you
        game::SetEntityCollision(b.body, true);
        b.walk_through = false;
        LOG("[puppet] body %d left the vehicle, solid %d", b.slot, game::EntityCollision(b.body));
    }
    return vehicle != nullptr;
}

bool NearYou(const game::WorldTransform& at, void* local_entity) {
    game::WorldTransform me{};
    return local_entity && game::GetWorldTransform(local_entity, &me) &&
           std::hypot(at.pos[0] - me.pos[0], at.pos[1] - me.pos[1], at.pos[2] - me.pos[2]) < 20.0;
}

// The oxygen mask (public #28; log only): what the player wears against what the body's own ModelControl shows a moment later.
void CheckMask(Body& b, int want, void* local_entity, ULONGLONG now) {
    if (!b.mask.Step(want, now)) return;
    constexpr const char* kLook[] = {"off", "on, shield closed", "on, shield open"};
    const int shown = game::ShownMask(b.body);
    LOG("[mask] body %d: worn: %s; shown: %s", b.slot, kLook[want], shown < 0 ? "changing or not known" : kLook[shown]);
    selfcheck::Auto("mask-shown", shown == want, "body %d: %s", b.slot, kLook[want]);
    if (want && shown == want && !castload::WornOver(b.body, local_entity))  // a worn character covers it
        selfcheck::Ask("mask-shown", "The other player wears the oxygen mask: do you see it on their face?");
}

void TickBody(Body& b, FrameIn& in, const std::vector<session::PartnerPulse>& pulses_in) {
    game::SeatBody(b.slot, nullptr, nullptr, {});
    const ULONGLONG now = in.now;
    void* const local_entity = in.local;
    const bool follow = Follows(b);
    const bool fed = b.source == Source::partner;  // the partner's poses drive it (else only your own, following)
    const Partner& pt = PartnerOf(b);              // its slot's player (slot 1's for a stand-in that mirrors)
    const PartnerIn& pin = in.partners[b.stand_in && b.source == Source::partner ? 1 : b.slot];
    const bool connected = pin.connected;
    if (!g_ready) {  // loading: the body is not touched (the partner's poses wait; playback restarts after)
        DropPulses(b, false);
        game::TrackBodyMotion(b.slot, nullptr);
        game::StopMirror(b.body, false);
        if (g_cutscene && !g_loading) game::HideBody(b.body, true), HideParts(b, true, now);  // a cutscene right after a load
        return;
    }
    // The private room (issue #27): its actions (shower, drink...) play as short scenes, which hid the copy for each
    // one. While its player wears the room suit, their scenes do not hide it: their poses and animation keep coming
    // (frame.cpp sends them in scenes too), so the copy plays them in the room.
    // A test body following you (F10, no partner) goes by your own suit, so the room can be checked alone.
    // Trying suits on in the customization menu changes the suit for a moment (suit 2 -> 0 -> 2, test 23:47): the copy
    // went to the whole suit and back. Once in the room clothes it keeps them until its player has left the room.
    if (fed && !follow && pt.have_suit) {
        const bool room_suit = pt.suit.suit == kRoomSuit || pt.suit.suit == kShowerSuit;
        if (room_suit && !b.in_room) {
            game::WorldTransform me{};
            const bool have = local_entity && game::GetWorldTransform(local_entity, &me);
            b.room_logged = false;  // MakeRoom says again how close you two are
            LOG("[puppet] body %d enters the private room (suit %u, their scene %d): %.1f m from you, you are %s a private room", b.slot,
                pt.suit.suit, pt.cutscene, have ? std::hypot(pt.last.pos[0] - me.pos[0], pt.last.pos[1] - me.pos[1], pt.last.pos[2] - me.pos[2]) : -1.0,
                game::PrivateRoom(game::ReadGameState()) ? "in" : "not in");
        }
        if (room_suit) b.in_room = true, b.room_look = pt.suit;
        else if (!pt.have_gear || !(pt.look.equip_shown & net::Gear::kInRoom)) b.in_room = false;
    } else {
        b.in_room = false;
    }
    bool in_room = b.in_room;
    if (follow && !connected && local_entity) {
        game::Look mine;
        in_room = game::ReadLook(local_entity, &mine) && (mine.suit == kRoomSuit || mine.suit == kShowerSuit);
    }
    // A bath is no room action: should the game play a scene in it, the body goes, it does not stand in the water.
    const bool hidden = bodies::BodyHidden(g_cutscene, pt.cutscene, in_room && !places::Bathing(pt.player));
    if (hidden || g_loading) b.worn_quiet_ms = now;
    // Its player's worn parts (issue #36): the partner's message, or yours for a test copy following you.
    if (connected && !follow ? pt.have_worn : follow && g_have_my_worn)
        WearSet(b, connected && !follow ? pt.worn : g_my_worn, local_entity);
    if (follow && !connected) SyncMeshSwitches(b, local_entity, now);
    if (connected && !follow && !g_cutscene && !pt.cutscene) ApplyPartnerMeshes(b, pt.meshes, now);
    game::HideBody(b.body, hidden);
    // The body's own state has the last word: leaving the room shows its gear again, also in the scene that plays then.
    if (!hidden) HideParts(b, false, now);
    HideRoomGear(b, in_room, now);
    if (hidden) HideParts(b, true, now);
    // Your cutscene, or theirs: the body is hidden where it stands, not dragged along (theirs would play the scene's
    // moves and positions in your world). Their poses meanwhile are not kept.
    if (hidden) {
        DropPulses(b, true);           // hidden: nothing to play
        game::ForgetWeapons(true);     // its guns, made for the copies: out of the world too
        game::ForgetShownCargo(true);  // its cargo copies are entities of their own: off while it is hidden
        game::ApplyFlashlight(b.body, false);  // or its light went on without it
        game::TrackBodyMotion(b.slot, nullptr);
        game::StopMirror(b.body, false);
        return;
    }
    // A private-room action (shower, drink, sit...) plays on its player's game as a scene: the scene moves their
    // character and then lets it go. The copy only gets the animation values, so it went into the scene's pose and
    // never came out (2026-12-11 test: the host's copy stayed sitting after the host stood up, Action_Rewind and the
    // other end pulses fired). While such a scene plays, the copy keeps the animation it had before it, standing at
    // their spot; their animation comes back when the scene ends. Their poses keep coming (it follows them).
    const bool room_scene = in_room && pt.cutscene;
    if (room_scene != b.room_scene) {
        b.room_scene = room_scene;
        // The scene's first animation values (sitting down...) come before its scene flag, so the copy held the start
        // of the sit (2026-12-11 second test: it stayed crouched). Hold what it had about 1 s before instead.
        if (room_scene && !b.anim_history.empty()) {
            auto it = b.anim_history.begin();
            while (std::next(it) != b.anim_history.end() && now - std::next(it)->first >= 1000) ++it;
            if (it->second.hash == b.partner_anim.hash && it->second.values.size() == b.partner_anim.values.size())
                b.partner_anim = it->second;
        }
        LOG("[puppet] body %d: %s", b.slot,
            room_scene ? "a private-room action (a scene) started: the copy keeps its animation until it ends"
                       : "the private-room action ended: their animation again");
    }
    if (fed && !room_scene) {
        TakePartnerAnim(b, pin.anim);
        if (!b.partner_anim.values.empty() && (b.anim_history.empty() || now - b.anim_history.back().first >= 100))
            b.anim_history.emplace_back(now, b.partner_anim);
        while (!b.anim_history.empty() && now - b.anim_history.front().first > 2000) b.anim_history.pop_front();
    }
    if (fed && !room_scene)
        for (const session::PartnerPulse& pp : pulses_in) {  // checked against the body's table (the anim block's rule)
            const std::uint16_t i = pp.pulse.index;
            if (follow || b.partner_anim.values.empty() || pp.hash != b.partner_anim.hash ||
                i >= b.partner_anim.values.size() || b.partner_anim.types[i] != 0) {
                if (!follow) ++b.pulse_stats.bad_table;
                continue;
            }
            if (in_room) {  // a room scene's start can come before its scene flag: never into the scene's pose
                char name[64] = {};
                game::AnimVarName(b.partner_anim.hash, i, name, sizeof(name));
                if (std::strcmp(name, "Is_SeqForceReset") == 0) continue;
            }
            b.pulse_queue.Add({pp.pulse.id, i, pp.pulse.seq, now});
        }
    PulseLog(b, now);
    if (pin.pose && fed) {
        b.timeline.Add(*pin.pose);
        if (!b.partner_anim.values.empty() && !b.timeline.empty()) {
            b.anim_at.push_back({pin.pose->seq, b.partner_anim});
            if (b.anim_at.size() > 128) b.anim_at.pop_front();
        }
    }
    const double frame_ms = FrameMs(b);

    static const ULONGLONG kCheckpoints[] = {1000, 5000, 30000, 120000};
    if (b.checkpoint < 4 && now >= b.made_ms && now - b.made_ms >= kCheckpoints[b.checkpoint]) {
        LOG("[puppet] still running %llu s after making body %d (%llu moves so far; bodies now %d)",
            kCheckpoints[b.checkpoint] / 1000, b.slot, b.moves, CountBodies());
        if (b.checkpoint < 2) {  // after 1 s and 5 s: is it drawn, next to the local player
            probe::LogVisibility("body", b.body);
            probe::LogVisibility("you ", local_entity);
            LOG("[puppet] body %d's model (animation) updates so far: %llu", b.slot, game::BodyModelUpdates(b.slot));
            // The hat and glasses the owner wears are not equipment slots 11 / 12 ("you show" never lists them): compare
            // your direct parts with the body's to find where they live (2026-12-11).
            if (b.checkpoint == 1 && local_entity) {
                const auto parts_of = [](void* e) {
                    std::string out;
                    int n = 0;
                    for (void* c = Field(e, 0x88); c && n < 96 && out.size() < 900; c = Field(c, 0x90), ++n)
                        (((out += ' ') += game::ClassName(c)) += Field(c, 0x88) ? "(+)" : "");
                    return out;
                };
                LOG("[puppet] your direct parts:%s", parts_of(local_entity).c_str());
                LOG("[puppet] body %d's direct parts:%s", b.slot, parts_of(b.body).c_str());
                for (int i : {11, 12}) {  // cap, glasses: what the slots hold, on you and on the body
                    const auto slot = [i](void* owner) {
                        void* e = game::EquipmentEntity(owner, i);
                        std::uint8_t shown[2] = {};
                        std::uint64_t flags = 0;
                        if (e) game::ReadMemory(static_cast<char*>(e) + 0x366, shown, 2),
                               game::ReadMemory(static_cast<char*>(e) + 0x98, &flags, 8);
                        char buf[200];
                        std::snprintf(buf, sizeof(buf), "%s %p, flags %016llX, shown %u/%u, parent %s", e ? game::ClassName(e) : "-",
                                      e, static_cast<unsigned long long>(flags), shown[0], shown[1],
                                      !e ? "-" : Field(e, 0x80) == owner ? "the owner" : Field(e, 0x80) ? game::ClassName(Field(e, 0x80)) : "none");
                        return std::string(buf);
                    };
                    LOG("[puppet] slot %d (%s): yours %s; body %d's %s", i, i == 11 ? "cap" : "glasses", slot(local_entity).c_str(),
                        b.slot, slot(b.body).c_str());
                }
            }
        }
        ++b.checkpoint;
    }
    if (local_entity && pt.have_suit && !follow) {
        game::ApplyLook(b.body, local_entity, in_room ? b.room_look : pt.suit, now);
    } else if (local_entity) {  // no partner (F8, F10 tests): yours
        game::Look mine;
        if (game::ReadLook(local_entity, &mine)) game::ApplyLook(b.body, local_entity, mine, now);
    }
    if (local_entity && pt.have_boots && !follow)
        game::ApplyBoots(b.body, local_entity, pt.boots);
    else if (local_entity)
        game::SyncBoots(b.body, local_entity);  // no partner (F8, F10 tests): yours
    saves::NotePartnerBody(true);
    if (local_entity && !in.tinted) {  // a guest's own suit has their player's colour, like their body elsewhere
        // Player 2 purple as in the two-player mod; player 3 (the second guest) amber.
        game::TintOwnSuit(bodies::PickedColour(game::SuitChoice(), in.guest ? in.my_player : 1));
        in.tinted = true;
    }
    if (local_entity) {  // the suit lights: the partner's state, in the colour of the player this body shows
        game::BodyLights lights;
        lights.partner = pt.have_gear && (pt.look.flags & net::Gear::kHasLights) && connected && !follow;
        // Slot 1: purple on the host's screen, blue elsewhere (the two-player rule, role "off" included); the other
        // slots: the next players' colours (bodies_logic.hpp).
        lights.colour = b.slot == 1 ? (in.host ? bodies::SuitColour::purple : bodies::SuitColour::blue)
                                    : bodies::ColourOfPlayer(bodies::PlayerOfSlot(b.slot, in.my_player));
        // The colour that player picked (gear byte 41), once their gear has come.
        if (pt.have_gear && pt.look.colour) lights.colour = bodies::PickedColour(pt.look.colour, 0);
        b.colour = lights.colour;
        game::SetOdradekColour(b.body, b.slot, lights.colour);
        gearlights::Tint(b.body, b.slot, lights.colour, now);
        // With no partner's lights (an F8 test body in slot 1, or before their first gear message) slot 1 shows your
        // state in its own colour too: it was plain blue, like the host's own suit (owner's test, 2026-12-10).
        lights.tint_yours = b.slot != 1 || !lights.partner;
        lights.suit = pt.look.suit_light, lights.battery = pt.look.battery_light;
        lights.have_equip = lights.partner && (pt.look.flags & net::Gear::kHasEquip);
        lights.equip.exo = pt.look.exo;
        lights.equip.exo_light = pt.look.exo_light, lights.equip.mask_light = pt.look.mask_light;
        lights.equip.exo_wear = pt.look.exo_wear, lights.equip.mask_wear = pt.look.mask_wear;
        game::ApplySuitGlow(b.body, local_entity, lights, now);
        game::KeepNormalShadows(b.body, local_entity, now);
    }
    {  // the partner's backpack (yours with no partner): before the cargo in its pouches
        const bool theirs = pt.have_backpack && connected && !follow;
        if (theirs || g_have_my_backpack)
            game::ApplyBackpack(b.body, theirs ? pt.backpack : g_my_backpack, now);
        const bool down = backpack::PutDown(pt.backpack, theirs, in_room);
        game::PlaceBackpack(b.body, pt.backpack.place, down, now);
        BeltsAsBackpack(b, down);
        if (const auto* dirt = game::DirtForBody(in_room, connected, follow, pt.have_dirt ? &pt.dirt : nullptr,
                                                 g_have_my_dirt ? &g_my_dirt : nullptr))
            game::ApplyDirt(b.body, *dirt, now);
    }
    // The partner's cargo (yours with no partner, and while F10 makes it follow you). Not before the body has been
    // placed and has stood there a second: the copies' entities spawn where the body is, and one made at its creation
    // spot flashes there before it follows the body (the stack seen in mid-air at a join).
    // In the private room the player carries nothing on show (issue #27: the copy's body slots kept their cargo).
    static const net::Cargo kNoCargo{};
    const bool theirs = !in_room && pt.have_cargo && connected && !follow;
    const int owner = theirs && !b.stand_in ? bodies::PlayerOfSlot(b.slot, in.my_player) - 1 : -1;  // session number
    if (b.moves > 0 && now - b.made_ms >= 1000)
        game::ShowCargo(b.body, in_room ? kNoCargo : theirs ? pt.cargo : g_my_cargo, owner);
    // No guns in the room either: one stayed in the air where the hidden backpack holds it (2026-12-11 photos).
    if (in_room) game::ForgetWeapons(true);
    else if (b.moves > 0 && now - b.made_ms >= 1000) game::ApplyWeapons(b.body, now);
    // The partner's canteen, cap and glasses (issues #11, #12): shown on the body as their player shows them (yours with
    // no partner). The body's equipment update is muted, so nothing else shows them. Every 100 ms.
    if (local_entity && now - b.equip_ms >= 100) {
        b.equip_ms = now;
        const bool room_gear = in_room || game::PrivateRoom(game::ReadGameState());
        const auto mirrored = bodies::EquipmentMask(room_gear);
        constexpr std::uint32_t kTools = 1 | 2 | 8;  // the Strand, the blood boomerang, the Dollman (entries 1, 2, 4)
        std::uint32_t mask = 0;
        if (connected && !follow) {  // the partner's, once its gear says (an older build's never does: left alone)
            if (pt.have_gear && (pt.look.flags & net::Gear::kHasShown)) {
                game::ApplyEquipmentShown(b.body, bodies::PartnerAppearance(pt.look.equip_shown, room_gear), mirrored, local_entity);
                const std::uint32_t shown = pt.look.equip_shown;
                const std::uint32_t parts = shown & net::Gear::kStrandPartsKnown ? (shown >> net::Gear::kStrandPartShift) & 7u : ~0u;
                // In the room the tools are put away, parts too: the Strand showed in the
                // private room (2026-12-13 photos).
                if (room_gear) game::ApplyTools(b.body, 0, kTools, 0);
                else game::ApplyTools(b.body, (shown & ~net::Gear::kFlashlight) >> net::Gear::kToolShift, kTools, pt.look.held_weapon, parts);
            }
        } else if (game::EquipmentShown(local_entity, &mask)) {  // no partner (F8, F10 tests): yours
            game::ApplyEquipmentShown(b.body, bodies::PartnerAppearance(mask, room_gear), mirrored, local_entity);
            std::uint32_t parts = ~0u;
            if (!game::StrandParts(local_entity, &parts)) parts = ~0u;
            game::ApplyTools(b.body, game::ToolsInHand(local_entity), kTools, game::HeldWeaponId(local_entity), parts);
        }
    }
    // A backpack that inits after the body was made claims the backpack marker later: take it back then too.
    if (now - b.markers_ms >= 1000) b.markers_ms = now, game::TakeBodyMarkers(b.body), CordAsPod(b);
    if (pt.have_gear && !follow) {  // the partner's hood and scans, as their gear messages say
        game::StopCopiedOdradek(b.body);   // the latched Odradek inputs F10 copied from yours
        const bool hood = (pt.look.flags & net::Gear::kHasHood) != 0;
        bool own_up = false;
        std::uint8_t type = pt.look.hood_type;
        if (!hood) game::ReadHood(b.body, &own_up, &type);  // not sent (an older mod): down, its own type
        game::ApplyHood(b.body, hood && pt.look.hood_up, type);
        if constexpr (kDevTools)
            CheckMask(b, wind::MaskLook(hood && pt.look.hood_up && type == 1, pt.look.mask_open), local_entity, now);
        if (pt.look.flags & net::Gear::kHasOdradek)
            game::ApplyScans(b.body, pt.look.scans, pt.look.flags & net::Gear::kHasScanDir ? pt.look.scan_yaw : -1);
        const bool light = (pt.look.equip_shown & net::Gear::kFlashlight) != 0;
        game::ApplyFlashlight(b.body, light, light && (pt.look.flags & net::Gear::kHasScanDir) ? pt.look.scan_yaw : -1, pt.look.light_pitch);
    } else if (local_entity) {  // no partner (F8, F10 tests): yours, through the same calls
        bool up = false;
        std::uint8_t type = 0;
        if (game::ReadHood(local_entity, &up, &type)) game::ApplyHood(b.body, up, type);
        game::EquipLights mine;
        if constexpr (kDevTools)
            if (game::ReadEquipLights(local_entity, &mine)) CheckMask(b, wind::MaskLook(up && type == 1, mine.mask_open), local_entity, now);
        std::uint8_t scans = 0;
        std::int32_t yaw = -1;
        if (game::CountScans(local_entity, &scans, &yaw)) game::ApplyScans(b.body, scans, yaw);
        game::MirrorOdradek(b.body, local_entity);
        std::int32_t light_yaw = -1;
        std::int8_t light_pitch = 0;
        game::FlashlightAim(&light_yaw, &light_pitch);
        game::ApplyFlashlight(b.body, game::FlashlightOn(), light_yaw, light_pitch);
    } else {
        game::StopMirror(b.body, true);
        game::ApplyFlashlight(b.body, false);
    }
    if (!b.solid && !b.walk_through && local_entity) b.solid = game::MakeSolid(b.body, local_entity);
    // Every frame: your pose (following), or the partner's played back between the received ones.
    net::Pose shown;
    std::uint32_t shown_seq = 0;
    const game::AnimVars* anim = nullptr;
    bool show = false;
    const bool following = follow && FollowPose(b.slot, now, &shown, &anim);
    if (following) {
        show = true;
    } else if (fed && b.timeline.Sample(frame_ms, &shown, &shown_seq)) {  // (also while F10 waits for its first sample)
        anim = AnimFor(b, shown_seq), show = true;
        const double side = b.stand_in ? bodies::PartnerMirrorSide(b.slot) : 0.0;  // a stand-in: beside the partner
        for (int i = 0; i < 3 && side != 0.0; ++i) shown.pos[i] += side * shown.rot[i];
    }
    EndPulses(b, show ? anim : nullptr);  // before ApplyAnimVars: what the body's graph has evaluated
    if (show) {
        game::WorldTransform at{};
        for (int i = 0; i < 3; ++i) at.pos[i] = shown.pos[i];
        for (int i = 0; i < 9; ++i) at.rot[i] = shown.rot[i];
        const bool seated = !following && SitBody(b, shown, local_entity, &at);
        if (!following && !seated) MakeRoom(b, local_entity, in.host, now, &at);
        LARGE_INTEGER t0, t1, t2;
        QueryPerformanceCounter(&t0);
        if (game::PlaceEntity(b.body, at)) {
            if (b.moves++ == 0)
                LOG("[puppet] moving body %d to %s", b.slot, following ? "your pose (following)" : "the partner's pose");
            for (int i = 0; i < 3; ++i) b.drawn[i] = at.pos[i];
            b.drawn_frame = g_frame;
            game::TrackBodyMotion(b.slot, seated ? nullptr : at.pos);
            if constexpr (kDevTools) footprints::NoteBody(b.slot, b.body, at.pos, !seated && !b.in_room, now);
            QueryPerformanceCounter(&t1);
            if (anim) game::ApplyAnimVars(b.body, *anim);
            if (anim && !following) FirePulses(b, shown_seq, now);  // after the pose's own values (Pickup_Type, ...)
            if constexpr (kDevTools) {
                const bool pulsed = std::any_of(b.held_pulses.begin(), b.held_pulses.end(), [](const HeldPulse& h) {
                    return h.index == melee::kRewind && h.frames == 0;
                });
                if (anim) b.melee.Tick(b.slot == 1 ? "body 1" : b.slot == 2 ? "body 2" : "body 3", b.body, *anim, pulsed, now);
                if (anim && b.wind.Tick(b.slot == 1 ? "body 1" : b.slot == 2 ? "body 2" : "body 3", b.body, *anim, now) && NearYou(at, local_entity))
                    selfcheck::Ask("wind-shown", "There is strong wind: does the other player lean into it, the way you do?");
            }
            if (following) game::CopyChildAnims(b.body, local_entity);
            b.tags.Tick(b.slot == 1 ? "body" : b.slot == 2 ? "body 2" : "body 3", b.body, now);
            QueryPerformanceCounter(&t2);
            const double place = Ms(t0, t1), set = Ms(t1, t2);
            b.cost.place_ms += place, b.cost.anim_ms += set, ++b.cost.frames;
            b.cost.worst_ms = std::max(b.cost.worst_ms, place + set);
            LogCost(b, now);
        } else {
            game::SetBodyMover(b.slot, nullptr);
            game::StopMirror(b.body, false);  // not hidden here: placement only runs outside cutscenes
            game::IgnoreTriggersFor(b.slot, nullptr);
            game::RegisterBody(b.slot, nullptr);
            DropPulses(b, false);
            LOG("[puppet] placing body %d failed: forgotten (game features are off now)", b.slot);
            b.body = nullptr;  // the game faulted: forget it (game features are off now)
            b.made_order = 0;
            b.hidden_parts.clear();
            b.room_hidden.clear();
        }
    } else {
        game::TrackBodyMotion(b.slot, nullptr);  // not placed this frame: it slows to a stop
    }
}

void LogBodies(const char* why) {
    char line[256];
    int len = 0;
    for (int s = 1; s <= kMaxBodies; ++s) {
        const Body& b = g_bodies[s];
        len += std::snprintf(line + len, sizeof(line) - static_cast<std::size_t>(len), "%s%d: %s", s > 1 ? ", " : "", s,
                             b.body ? (!b.stand_in ? "the partner's" : b.source == Source::partner ? "mirrors the partner"
                                                                                              : "follows you")
                             : b.removing ? "being removed"
                                          : "none");
    }
    LOG("[puppet] %s: bodies %s; F10 follow %s", why, line, g_follow ? "on" : "off");
}

}  // namespace

// Parts census (issue #36, step 1 of docs/re/equipment-replication-plan.md; log only): once a second, every part
// (child entity, depth first) on your player that appeared, went, or changed its resource or model since the last
// look: class, parent, the equipment slot it fills, visible bit (+0x98 bit 1), hidden override (bit 2), the
// +0x366/+0x367 draw rule, its resource (Entity+0x68 is a StreamingRef: node -> entry, entry+0x20 the resource,
// resource+0x10 its GUID), its model (+0xC8), and how many bodies have a part made from the same resource.
// d7790f7 read +0x68 as the resource itself: wrong (all "?"); and items that swap a model in place were not seen.
void PartsCensus(ULONGLONG now, void* me) {
    struct Seen { void* part; void* res; void* model; std::uint64_t vis; };
    static void* s_me = nullptr;
    static ULONGLONG s_ms = 0;
    static std::vector<Seen> s_parts;
    static int s_lines = 0;
    if (!me || now - s_ms < 1000 || s_lines > 3000) return;
    s_ms = now;
    std::vector<void*> found;
    CollectChildren(me, 0, found);
    std::vector<Seen> parts;
    for (void* p : found) {
        std::uint64_t f = 0;
        game::ReadMemory(static_cast<char*>(p) + 0x98, &f, 8);
        parts.push_back({p, PartResource(p), Field(p, 0xC8), f & 6});
    }
    int vis_changes = 0, now_hidden = 0;
    for (const Seen& n : parts) {
        now_hidden += n.vis != 2;
        for (const Seen& o : s_parts) vis_changes += o.part == n.part && o.vis != n.vis;
    }
    const bool first = me != s_me;
    if (first) s_me = me, s_parts.clear(), game::WatchVisibility(me), LOG("[parts] census of your player: %zu part(s) now (listed once, then changes)", parts.size());
    // 11151c2: the owner's own gear and clothes vanished after F8 with no part removed: log when visibility flips.
    if (!first && vis_changes) {
        ++s_lines, LOG("[parts] %d of your parts changed visible/override; now %d of %zu not plain visible", vis_changes, now_hidden, parts.size());
        // Which ones (the owner: the Strand is pulled from Sam's belt, not crafted gear, so the rope in the hand may
        // be a part of yours that only turns visible): each with its resource GUID and whether a body has it.
        for (const Seen& n : parts)
            for (const Seen& o : s_parts)
                if (o.part == n.part && o.vis != n.vis && s_lines < 3000) {
                    std::uint64_t guid[2] = {};
                    if (n.res) game::ReadMemory(static_cast<char*>(n.res) + 0x10, guid, 16);
                    void* parent = Field(n.part, 0x80);
                    ++s_lines;
                    LOG("[parts]   %s %s %p (parent %s): visible %d -> %d, override %d -> %d, res %016llX%016llX",
                        n.vis & 2 ? "shows" : "hides", game::ClassName(n.part), n.part, parent == me ? "you" : game::ClassName(parent),
                        (o.vis & 2) ? 1 : 0, (n.vis & 2) ? 1 : 0, (o.vis & 4) ? 1 : 0, (n.vis & 4) ? 1 : 0,
                        static_cast<unsigned long long>(guid[0]), static_cast<unsigned long long>(guid[1]));
                }
    }
    void* slots[19] = {};
    for (int i = 0; i < 19; ++i) slots[i] = game::EquipmentEntity(me, i);
    std::vector<std::vector<void*>> body_res;  // each body's part resources, read once per pass
    for (int s = 1; s <= kMaxBodies; ++s) {
        if (!g_bodies[s].body) continue;
        std::vector<void*> theirs, res;
        CollectChildren(g_bodies[s].body, 0, theirs);
        for (void* t : theirs) res.push_back(PartResource(t));
        body_res.push_back(std::move(res));
    }
    for (const Seen& n : parts) {
        const auto old = std::find_if(s_parts.begin(), s_parts.end(), [&](const Seen& o) { return o.part == n.part; });
        if (old != s_parts.end() && old->res == n.res && old->model == n.model) continue;
        void* p = n.part;
        int depth = 0, slot = -1;
        for (void* q = Field(p, 0x80); q && q != me && depth < 16; q = Field(q, 0x80)) ++depth;
        for (int i = 0; i < 19; ++i) slot = slots[i] == p ? i : slot;
        std::uint64_t flags = 0, guid[2] = {};
        std::uint8_t shown[2] = {};
        game::ReadMemory(static_cast<char*>(p) + 0x98, &flags, 8);
        game::ReadMemory(static_cast<char*>(p) + 0x366, shown, 2);
        if (n.res) game::ReadMemory(static_cast<char*>(n.res) + 0x10, guid, 16);
        int in_bodies = 0;
        for (const auto& r : body_res) in_bodies += n.res && std::find(r.begin(), r.end(), n.res) != r.end();
        void* parent = Field(p, 0x80);
        ++s_lines;
        // What it is (the owner, 2026-12-22: "keep better record of everything attached to the body"): its slot's name,
        // its skeleton and its own components past the usual ones. Collected in docs/re/player-parts.md.
        static const char* const kSlot[19] = {"Backpack", "OdradekArm", "BBPod", "BB", "Canteen", "Shoes", "SpareShoes",
            "RingTerminal", "FakeHolo", "DollMan", "AmmoLoader", "Cap", "Glasses", "Glove", "BoomerangHolder",
            "HandgunHolster", "Harmonica", "WeaponProhibitedRing", "HoodBalloon"};
        const probe::SkeletonSummary sk = probe::SummarizeSkeleton(p);
        std::string comps;
        const std::string sig = game::PartSignature(p);
        for (std::size_t a = sig.find('|'); a != std::string::npos && comps.size() < 160;) {
            const std::size_t e = sig.find('|', a + 1);
            std::string c = sig.substr(a + 1, (e == std::string::npos ? sig.size() : e) - a - 1);
            a = e;
            if (c.rfind(".?AV", 0) == 0) c = c.substr(4);
            if (c.size() > 2 && c.ends_with("@@")) c.resize(c.size() - 2);
            if (c.rfind("DS", 0) == 0 && c.find("MeshAlpha") == std::string::npos && c.find("MultiVisibility") == std::string::npos)
                comps += (comps.empty() ? "" : ",") + c;
        }
        LOG("[parts] %c what: %p is %s; skeleton %d joints (%d hair%s%s); %s", first ? '=' : '+', p, slot >= 0 ? kSlot[slot] : "no slot",
            sk.joints, sk.hair, sk.sample.empty() ? "" : ", e.g. ", sk.sample.c_str(), comps.empty() ? "no DS components" : comps.c_str());
        LOG("[parts] %c %s %p: depth %d, parent %s%s, slot %d, visible %d, override %d, shown %u/%u, res %s %016llX%016llX, "
            "model %s, bodies with it: %d",
            first ? '=' : old == s_parts.end() ? '+' : '~', game::ClassName(p), p, depth,
            parent == me ? "you" : game::ClassName(parent),
            parent == me ? "" : (std::find(std::begin(slots), std::end(slots), parent) != std::end(slots) ? " (a slot)" : ""),
            slot, (flags & 2) ? 1 : 0, (flags & 4) ? 1 : 0, shown[0], shown[1], n.res ? game::ClassName(n.res) : "-",
            static_cast<unsigned long long>(guid[0]), static_cast<unsigned long long>(guid[1]),
            n.model ? game::ClassName(n.model) : "-", in_bodies);
    }
    if (!first)
        for (const Seen& o : s_parts)
            if (std::find_if(parts.begin(), parts.end(), [&](const Seen& n) { return n.part == o.part; }) == parts.end())
                ++s_lines, LOG("[parts] - %p went", o.part);
    s_parts = std::move(parts);
}

void Tick(ULONGLONG now, void* local_entity, const PartnerIn (&partners)[bodies::kSlots], bool debug_keys) {
    PartsCensus(now, local_entity);
    game::LogPlayerList(now);  // Q5: is the gear wheel's player still you once bodies exist
    bool any_connected = false;
    for (int s = 1; s <= kMaxBodies; ++s) any_connected |= partners[s].connected;
    const bool partner_connected = partners[1].connected;  // slot 1: the partner of the two-player rules (F8, F9)
    LARGE_INTEGER tick_start;
    QueryPerformanceCounter(&tick_start);
    ++g_frame;
    for (int s = 1; s <= kMaxBodies; ++s) g_bodies[s].slot = s;
    {  // the host takes orders: the rule is on while this game is a connected guest
        static ULONGLONG s_order_role_ms = 0;
        static bool s_order_guest = false;
        if (now - s_order_role_ms >= 1000)
            s_order_role_ms = now, s_order_guest = session::GetStatus().role == CoopRole::guest;
        orders::SetGuestConnected(s_order_guest && any_connected);
        int others = 0;
        for (int s = 1; s <= kMaxBodies; ++s) others += partners[s].connected ? 1 : 0;
        const int my_player = session::Active() ? session::MyPlayer() : -1;
        orders::NoteSession(my_player, others);
        saves::NoteSession(my_player, others, CountBodies());
    }
    // Before anything uses a body: has the game removed it, and is the world loading?
    WatchLocalPlayer(now, local_entity);
    for (int s = 1; s <= kMaxBodies; ++s) ForgetIfGameRemoved(g_bodies[s]);
    for (int slot = 1; slot <= kMaxBodies; ++slot) {
        Partner& pt = g_partners[slot];
        const bool was = pt.cutscene;
        if (!partners[slot].connected)
            pt.cutscene = false;
        else if (partners[slot].pose)
            pt.cutscene = (partners[slot].pose->flags & net::Pose::kInCutscene) != 0;
        // Their scene may have moved their character anywhere: playback starts again from their next pose (no glide
        // from where the body stood across the map). Slot 1's also restarts the stand-ins that mirror it.
        if (was && !pt.cutscene)
            for (int s = 1; s <= kMaxBodies; ++s)
                if (&PartnerOf(g_bodies[s]) == &pt) ResetPlayback(g_bodies[s]);
    }
    game::WatchDeletedDrops();
    if (debug_keys) probe::WatchCutsceneSigns(local_entity);
    if (debug_keys && GameHasFocus()) {
        if (Pressed(VK_F6, 2)) {
            LOG("[puppet] F6: read-only probe of the local player");
            probe::LogPlayer(local_entity, game::PlayerResource());
            for (int s = 1; s <= kMaxBodies && g_ready; ++s) {
                Body& b = g_bodies[s];
                if (!b.body) continue;
                const game::BodySlotScope scope(s);
                LOG("[puppet] F6: body %d", s);
                game::LogBodyAnimation(b.body, local_entity);
                probe::LogParts(b.body, local_entity);
            }
            LogBodies("F6");
            game::LogMarkerCategories("at F6");
        }
        if (Pressed(VK_F11, 5)) {
            LOG("[puppet] F11: skeletons of you and the humans near you (reads only)");
            void* humans[128];
            const int n = game::RecentHumans(humans, 128);
            probe::LogSkeletons(local_entity, humans, n);
        }
        if (Pressed(VK_F7, 3)) MakePlayer(g_bodies[1]);
    }
    // The skeleton watch (always on since issue #58, playable characters): every 3 s, each human whose
    // skeleton is not logged yet, within 80 m (reads only; once per skeleton per game run).
    static ULONGLONG s_skel_ms = 0;
    // Every second during a cutscene (test 12-12 10:07: a 6 s cutscene got one look), else every 3 s.
    if (local_entity && g_ready && now - s_skel_ms >= (game::ReadGameState().cutscene ? 1000u : 3000u)) {
        s_skel_ms = now;
        static void* humans[512];  // static: game thread only, 4 KB off the stack
        const int n = game::RecentHumans(humans, 512);
        if (n) probe::LogSkeletons(local_entity, humans, n, true, 80.0);
    }
    if (debug_keys && GameHasFocus()) {
        // F8: a NEW body each press, in the lowest free slot: slot 1 is the partner's (as the two-player F8); slots 2
        // and 3 are stand-ins that mirror the partner beside them (one connected) or follow your own pose (none).
        if (Pressed(VK_F8, 0)) {
            unsigned used = 0;
            for (int s = 1; s <= kMaxBodies; ++s)
                if (g_bodies[s].body || g_bodies[s].removing || g_bodies[s].drop_frames >= 0) used |= 1u << s;
            const int slot = bodies::FirstFreeSlot(used);
            if (!slot) {
                LOG("[puppet] F8: all %d body slots are taken (or still being removed): F9 removes the newest", kMaxBodies);
            } else {
                Body& b = g_bodies[slot];
                // A slot with its own player connected (three players) is theirs: F8 makes their body there.
                b.stand_in = slot != 1 && !partners[slot].connected;
                b.source = slot == 1 || partner_connected || partners[slot].connected ? Source::partner : Source::you;
                g_partners[slot].held = false;
                LOG("[puppet] F8: making body %d (%s)", slot,
                    slot == 1 ? "the partner's slot" : partner_connected ? "a stand-in mirroring the partner"
                                                                         : "a stand-in following you");
                void* before = b.body;
                if (!Make(b, local_entity)) LOG("[puppet] F8: press again next frame");
                if (b.body != before) b.auto_made = false;
                LogBodies("after F8");
            }
        }
        if (Pressed(VK_F9, 1)) {  // the newest body
            std::uint64_t order[bodies::kSlots] = {};
            for (int s = 1; s <= kMaxBodies; ++s) order[s] = g_bodies[s].body ? g_bodies[s].made_order : 0;
            const int slot = bodies::NewestSlot(order);
            if (!slot) {
                LOG("[puppet] F9: no body to remove");
            } else {
                // or the auto rule would make it again at once
                if (!g_bodies[slot].stand_in) g_partners[slot].held = partners[slot].connected;
                if (g_partners[slot].held) feed::Post("%s is taken out of your world (F9). F8 or a load brings them back", PartnerName(slot));
                LOG("[puppet] F9: removing body %d (the newest)", slot);
                Remove(g_bodies[slot]);
                LogBodies("after F9");
            }
        }
        if (Pressed(VK_F10, 4)) {
            g_follow = !g_follow;
            g_trail.clear();
            LOG("[puppet] F10: every body %s", g_follow ? "follows you (slot 1: your pose 1.5 s ago, 2 m to the right; "
                                                          "slot 2: 2 s, 2 m left; slot 3: 2.5 s, 4 m right)"
                                                        : "no longer follows you (stand-ins with no partner still do)");
        }
    }
    bool any_follows = false;
    for (int s = 1; s <= kMaxBodies; ++s) any_follows |= g_bodies[s].body && Follows(g_bodies[s]);
    if (any_follows) RecordTrail(now, local_entity);
    for (int s = 1; s <= kMaxBodies; ++s) {
        Body& b = g_bodies[s];
        const game::BodySlotScope scope(s);
        LogAfterRemoval(b);
        WatchRemoval(b, now);
        DeleteDrops(b);
    }
    for (int slot = 1; slot <= kMaxBodies; ++slot) AutoBody(slot, now, local_entity, partners[slot]);
    HandleGoTo(now, local_entity, partners);
    for (int slot = 1; slot <= kMaxBodies; ++slot) {
        const net::Gear* partner_gear = partners[slot].gear;
        Partner& pt = g_partners[slot];
        // AutoBody clears the previous occupant on a connection change. Only
        // consume the first fresh snapshot after that reset (#16).
        if (partners[slot].connected && session::TakePartnerDirt(partners[slot].player, &pt.dirt))
            pt.have_dirt = true;
        if (partner_gear && (partner_gear->flags & net::Gear::kHasBoots)) {
            if (!pt.have_boots) LOG("[puppet] %s's boots arrive: the body wears theirs now", PartnerName(slot));
            pt.boots.target = partner_gear->boots;
            pt.boots.shoe_hide = partner_gear->shoe_hide;
            pt.have_boots = true;
        }
        if (partner_gear) {
            if (!pt.have_gear)
                LOG("[puppet] %s's gear arrives: the body's hood and Odradek follow theirs (hood %s, Odradek %s)",
                    PartnerName(slot), (partner_gear->flags & net::Gear::kHasHood) ? "sent" : "not sent",
                    (partner_gear->flags & net::Gear::kHasOdradek) ? "sent" : "not sent");
            pt.look = *partner_gear;
            pt.have_gear = true;
            if (partner_gear->flags & net::Gear::kHasLook) {  // kept while their suit is changing (not sent then)
                const game::Look look{partner_gear->suit, partner_gear->camo, partner_gear->hair, partner_gear->skeleton};
                if (!pt.have_suit || look.suit != pt.suit.suit)
                    LOG("[puppet] %s wears suit %u (camouflage %u, hair %u, skeleton %u)", PartnerName(slot), look.suit,
                        look.camo, look.hair, look.skeleton);
                pt.suit = look;
                pt.have_suit = true;
            }
        }
    }
    // Each slot's pulses from its player's mailbox: always taken (kept only while a body can play them).
    static std::vector<session::PartnerPulse> s_pulse_in[bodies::kSlots];
    for (int slot = 1; slot <= kMaxBodies; ++slot) {
        s_pulse_in[slot].clear();
        if (partners[slot].player >= 0) session::TakePartnerPulses(partners[slot].player, &s_pulse_in[slot]);
    }
    static ULONGLONG s_role_ms = 0;
    static bool s_host = false, s_guest = false;
    if (now - s_role_ms >= 1000) {
        s_role_ms = now;
        const CoopRole role = session::GetStatus().role;
        s_host = role == CoopRole::host, s_guest = role == CoopRole::guest;
    }
    LogBodyLoad(now);
    const int me = session::MyPlayer();
    FrameIn in{now, local_entity, partners, s_host, s_guest, me >= 0 ? me + 1 : s_guest ? 2 : 1, false};
    for (int s = 1; s <= kMaxBodies; ++s) {  // in slot order: MakeRoom keeps a body away from the lower slots
        Body& b = g_bodies[s];
        if (!b.body) continue;
        const game::BodySlotScope scope(s);
        TickBody(b, in, s_pulse_in[b.stand_in && b.source == Source::partner ? 1 : s]);
    }
    // Your own suit colour every frame, body or not (as the two-player mod): set while you are a guest, back to blue
    // when the session ends.
    if (local_entity && !in.tinted)
        game::TintOwnSuit(bodies::PickedColour(game::SuitChoice(), in.guest ? in.my_player : 1));
    if (local_entity) {
        const auto mine = bodies::PickedColour(game::SuitChoice(), in.guest ? in.my_player : 1);
        game::SetOdradekColour(local_entity, 0, mine);
        gearlights::Tint(local_entity, 0, mine, now);
    }
    LARGE_INTEGER tick_end;
    QueryPerformanceCounter(&tick_end);
    PerfLog(now, CountBodies(), Ms(tick_start, tick_end), debug_keys);
}

void SetWorn(int slot, const net::Worn* partner, const net::Worn* yours) {
    if (partner && bodies::ValidSlot(slot)) g_partners[slot].worn = *partner, g_partners[slot].have_worn = true;
    if (yours) g_my_worn = *yours, g_have_my_worn = true;
}

// Your worn parts, for the copies (issue #36): each Entity hanging directly on you with a skinned model and no cargo
// component (WornCandidate), by its resource's GUID, with its visibility, its attach mover's helper, second helper
// (a customized mover) and offset, and a glove's glow block.
// Issue #36, load by GUID (docs/re/equipment-replication-plan.md, "Binding a ref by GUID"): log once per resource
// what a receiver would need to bind its own StreamingRef to the part's file: the streaming entry's key GUID (+0x10),
// its path String (+0), the u32 at +8, and the node's flags (bit 59 bound). Log only.
void LogStreamEntry(void* part, const std::array<std::uint8_t, 16>& resource_guid) {
    static std::vector<std::array<std::uint8_t, 16>> s_seen;
    if (s_seen.size() >= 200 || std::find(s_seen.begin(), s_seen.end(), resource_guid) != s_seen.end()) return;
    s_seen.push_back(resource_guid);
    const char* node = static_cast<const char*>(Field(part, 0x68));
    const char* entry = node ? static_cast<const char*>(Field(const_cast<char*>(node), 0)) : nullptr;
    std::uint64_t flags = 0, key[2] = {};
    std::uint32_t u = 0;
    const char* str = nullptr;
    char path[200] = {};
    if (node) game::ReadMemory(node + 8, &flags, 8);
    if (entry) {
        game::ReadMemory(entry, &str, 8);
        game::ReadMemory(entry + 8, &u, 4);
        game::ReadMemory(entry + 0x10, key, 16);
        if (str) game::ReadMemory(str, path, sizeof(path) - 1);
    }
    for (char& c : path)
        if (c && (c < 32 || c > 126)) c = '?';
    LOG("[stream] part %s, resource %s: entry %p key %016llX%016llX, path \"%s\", u32 %08X, node flags %016llX%s",
        game::ClassName(part), GuidText(resource_guid).c_str(), entry, static_cast<unsigned long long>(key[0]),
        static_cast<unsigned long long>(key[1]), path, u, static_cast<unsigned long long>(flags),
        flags >> 59 & 1 ? " (bound)" : "");
}

bool ReadWorn(void* me, net::Worn* out, net::MeshSet* meshes) {
    if (!me) return false;
    std::vector<void*> parts;
    if (CollectChildren(me, 0, parts) && session::PartnerConnected()) SampleMeshes(me, parts, *meshes);
    else meshes->clear();
    out->parts.clear();
    static const float kIdentity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    const auto where = [](void* p, net::WornPart& w) {  // shown, and what its mover hangs it on
        std::uint64_t flags = 0;
        game::ReadMemory(static_cast<char*>(p) + 0x98, &flags, 8);
        if ((flags & 2) && !(flags & 4)) w.flags |= net::WornPart::kVisible;  // bit 2: hidden under a worn character
        void* mover = Field(p, 0xC0);
        if (mover && std::strstr(game::ClassName(mover), "AttachToHelperMover")) {
            const char* m = static_cast<const char*>(mover);
            if (game::ReadMemory(m + 0xD0, w.helper.data(), 16)) w.flags |= net::WornPart::kPinned;
            if (std::strstr(game::ClassName(mover), "Customized") && game::ReadMemory(m + 0x280, w.helper2.data(), 16))
                w.flags |= net::WornPart::kHelper2;
            if (game::ReadMemory(m + 0x60, w.offset.data(), 64) && std::memcmp(w.offset.data(), kIdentity, 64) != 0) {
                bool finite = true;
                for (float f : w.offset) finite &= std::isfinite(f);
                if (finite && (w.flags & net::WornPart::kPinned)) w.flags |= net::WornPart::kOffset;
            }
        }
    };
    const bool room = game::PrivateRoom(game::ReadGameState());
    std::vector<std::pair<std::uint8_t, void*>> held;
    game::HeldEntities(me, false, &held);
    std::uint8_t n[2] = {};
    for (const auto& [slot, e] : held) {
        net::WornPart w;
        w.guid = net::WornPart::HeldId(slot, n[slot - 8]++);
        if (out->parts.size() < 4 && Field(e, 0x80) == me) where(e, w), out->parts.push_back(w);
    }
    for (void* p : parts) {
        if (out->parts.size() >= net::kMaxWornParts) break;
        if (Field(p, 0x80) != me || IsWornPart(p) || !WornCandidate(p)) continue;
        if (game::FindComponent(p, "DSPlayerChiralCreatureComponent")) continue;  // creatures.cpp tells them
        // The private room hangs a cap and two pairs of glasses on its player to choose from; only what is in its slot is worn (2026-12-30: the
        // copy wore the others).
        if (room && ((p != game::EquipmentEntity(me, 11) && game::FindComponent(p, "DSPlayerCapComponent")) ||
                     (p != game::EquipmentEntity(me, 12) && game::FindComponent(p, "DSPlayerGlassesComponent")))) continue;
        net::WornPart w;
        if (!ResourceGuid(PartResource(p), &w.guid)) continue;
        LogStreamEntry(p, w.guid);
        where(p, w);
        if (void* glove = FindComponentSafe(p, "DSPlayerGloveComponent"))
            if (game::ReadMemory(static_cast<char*>(glove) + 0x50, w.glow.data(), 48)) w.flags |= net::WornPart::kGlow;
        if (ReadItemLook(me, p, &w.look)) w.flags |= net::WornPart::kLook;
        out->parts.push_back(w);
    }
    return true;
}

void SetLocalDirt(const net::Dirt& yours) {
    g_my_dirt = yours;
    g_have_my_dirt = true;
}

void SetBackpack(int slot, const net::Backpack* partner, const net::Backpack* yours) {
    if (partner && bodies::ValidSlot(slot)) g_partners[slot].backpack = *partner, g_partners[slot].have_backpack = true;
    if (yours) g_my_backpack = *yours, g_have_my_backpack = true;
}

void SetCargo(int slot, const net::Cargo* partner, const net::Cargo* yours) {
    if (partner && bodies::ValidSlot(slot)) g_partners[slot].cargo = *partner, g_partners[slot].have_cargo = true;
    if (yours) g_my_cargo = *yours;
}

bool HostPieceSlotType(int slot, std::uint32_t key, std::uint8_t* type) {
    if (!bodies::ValidSlot(slot) || !g_partners[slot].have_cargo) return false;
    for (const net::CargoPiece& p : g_partners[slot].cargo.pieces)
        if ((p.flags & net::kCargoHostPiece) && p.key == key) return *type = p.slot, true;
    return false;
}

void RequestGoToPartner(int player) { g_go_to.store(player < 0 ? bodies::kGoNearest : player); }

bool HasBody(int slot) { return game::BodyInSlot(slot) != nullptr; }

bool RemovalPending() {
    const ULONGLONG now = GetTickCount64();
    for (int s = 1; s <= kMaxBodies; ++s)
        if (g_bodies[s].removing && now - g_bodies[s].removing_ms < 15000) return true;
    return false;
}

bodies::SuitColour ColourInSlot(int slot) { return bodies::ValidSlot(slot) ? g_bodies[slot].colour : bodies::SuitColour::blue; }

bool InRoom(int slot) { return bodies::ValidSlot(slot) && g_bodies[slot].body && g_bodies[slot].in_room; }

Dress DressOf(int slot) {
    Dress d;
    if (!bodies::ValidSlot(slot) || !g_bodies[slot].body) return d;
    const Body& b = g_bodies[slot];
    const Partner& pt = g_partners[slot];
    d.body = true, d.shown = g_frame - b.drawn_frame <= 1;
    game::Look look;
    if (game::ReadLook(b.body, &look)) d.suit = look.suit;
    if (pt.have_suit) d.told = pt.suit.suit;
    for (int i = 0; i <= 18; ++i) {
        if (std::find(std::begin(kRoomKept), std::end(kRoomKept), i) != std::end(kRoomKept)) continue;
        void* e = game::EquipmentEntity(b.body, i);
        if (!e) continue;
        if (game::EntityHiddenOverride(e)) ++d.hidden;
        else d.drawn += game::EntityVisible(e);
    }
    game::WorldTransform t{};
    if (game::GetWorldTransform(b.body, &t)) d.apart = std::hypot(t.pos[0] - pt.last.pos[0], t.pos[1] - pt.last.pos[1], t.pos[2] - pt.last.pos[2]);
    const game::BodySlotScope scope(slot);
    std::vector<std::pair<void*, net::CargoPiece>> pieces;
    game::ShownPieces(&pieces);
    d.cargo = static_cast<int>(pieces.size());
    if (pt.have_cargo) d.cargo_told = static_cast<int>(pt.cargo.pieces.size());
    return d;
}

bool WornCharacter(int slot, std::uint8_t (&key)[16], bool* scene, std::uint8_t* pieces) {
    if (!bodies::ValidSlot(slot) || !g_bodies[slot].body) return false;
    const Body& b = g_bodies[slot];
    const Partner& pt = PartnerOf(b);
    const bool follow = Follows(b);
    if (!(follow ? g_have_my_worn : pt.have_worn)) return false;
    for (const net::WornPart& p : (follow ? g_my_worn : pt.worn).parts) {
        const bool in_room = b.in_room && !places::Bathing(pt.player);  // in a hot spring the player's own game keeps the character on
        if (!bodies::CharacterOn(p.Character(), in_room)) continue;
        std::memcpy(key, p.guid.data(), 16);
        *scene = bodies::BodyHidden(g_cutscene, !follow && pt.cutscene, in_room);
        *pieces = p.pieces;
        return true;
    }
    return false;
}

void ChildEntities(void* entity, std::vector<void*>& out) { CollectChildren(entity, 0, out); }

bool FollowsYou(int slot) { return bodies::ValidSlot(slot) && g_bodies[slot].body && Follows(g_bodies[slot]); }

bool IsWornPart(const void* p) {
    if (!p) return false;
    if (creatures::IsOurs(p) || grabhunters::IsOurs(p)) return true;
    for (int s = 1; s <= kMaxBodies; ++s)
        for (const Body::Worn& w : g_bodies[s].worn)
            if (w.part == p) return true;
    return false;
}

bool IsCopyPart(const void* p) {
    if (!p) return false;
    for (int s = 1; s <= kMaxBodies; ++s)
        if (g_bodies[s].body == p) return true;
    return IsWornPart(p);
}

}  // namespace ds2coop::puppet
