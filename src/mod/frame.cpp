#include "mod/frame.hpp"

#include <windows.h>

#include <cstdint>
#include <cmath>
#include <cstdio>
#include <algorithm>
#include <string>

#include "mod/bodies_logic.hpp"
#include "mod/game.hpp"
#include "mod/inspector.hpp"
#include "mod/gfxlog.hpp"
#include "mod/backpack.hpp"
#include "mod/dirt.hpp"
#include "mod/floor.hpp"
#include "mod/footprints.hpp"
#include "mod/crashlog.hpp"
#include "mod/clock.hpp"
#include "mod/enemies.hpp"
#include "mod/feed.hpp"
#include "mod/shotprobe.hpp"
#include "mod/storage.hpp"
#include "mod/weather.hpp"
#include "mod/hazards.hpp"
#include "mod/nativehaz.hpp"
#include "mod/slidemotion.hpp"
#include "mod/orderpicks.hpp"
#include "mod/qpid.hpp"
#include "mod/worldsync.hpp"
#include "mod/constructprobe.hpp"
#include "mod/quakeprobe.hpp"
#include "mod/animals.hpp"
#include "mod/visit.hpp"
#include "mod/worldcheck.hpp"
#include "mod/worldlog.hpp"
#include "mod/worldslot.hpp"
#include "mod/markers.hpp"
#include "mod/signprobe.hpp"
#include "mod/vehicleprobe.hpp"
#include "mod/featureprobe.hpp"
#include "mod/teleport.hpp"
#include "mod/travel.hpp"
#include "mod/places.hpp"
#include "mod/powers.hpp"
#include "mod/perks.hpp"
#include "mod/castload.hpp"
#include "mod/bodyparts.hpp"
#include "mod/handinprobe.hpp"
#include "mod/characters.hpp"
#include "mod/suits.hpp"
#include "mod/swarmtargets.hpp"
#include "mod/mute.hpp"
#include "mod/scanprobe.hpp"
#include "mod/shots.hpp"
#include "mod/creatures.hpp"
#include "mod/truckguns.hpp"
#include "mod/hookline.hpp"
#include "mod/partnerhits.hpp"
#include "mod/decoys.hpp"
#include "mod/watchers.hpp"
#include "mod/grabhunters.hpp"
#include "mod/edition.hpp"
#include "mod/specials.hpp"
#include "mod/throws.hpp"
#include "mod/stationprobe.hpp"
#include "mod/stationstock.hpp"
#include "mod/abilities.hpp"
#include "mod/fxprobe.hpp"
#include "mod/posts.hpp"
#include "mod/gunbox.hpp"
#include "mod/handprobe.hpp"
#include "mod/scenelog.hpp"
#include "mod/sceneplay.hpp"
#include "mod/orderlog.hpp"
#include "mod/score.hpp"
#include "mod/likes.hpp"
#include "mod/skinprobe.hpp"
#include "mod/voice.hpp"
#include "mod/faces.hpp"
#include "mod/pickups.hpp"
#include "mod/cargo.hpp"
#include "mod/cargotable.hpp"
#include "mod/outfit.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/music.hpp"
#include "mod/nametag.hpp"
#include "mod/party.hpp"
#include "mod/passenger.hpp"
#include "mod/combatprobe.hpp"
#include "mod/edition.hpp"
#include "mod/mirror.hpp"
#include "mod/motion.hpp"
#include "mod/petcat.hpp"
#include "mod/puppet.hpp"
#include "mod/session.hpp"
#include "mod/separate.hpp"
#include "mod/solo_area.hpp"
#include "mod/sharedcargo.hpp"
#include "mod/threep_logic.hpp"
#include "mod/trace.hpp"
#include "mod/weapons.hpp"
#include "mod/steam.hpp"
#include "net/pose.hpp"
#include "net/pulses.hpp"

namespace ds2coop::frame {

namespace {

constexpr int kSimulationStart = 0;  // Reflex-style marker ids: 0 simulation start ... 4/5 render submit (render thread)
constexpr ULONGLONG kHeartbeatMs = 60000;

using SetMarkerFn = void(__fastcall*)(void* self, int marker, void* token);
SetMarkerFn g_set_marker = nullptr;

bool g_debug_keys = false;  // set before the hook is enabled

// Touched only on the game thread, inside the tick.
DWORD g_game_thread = 0;
std::uint64_t g_frames = 0;
std::uint64_t g_frames_at_beat = 0;
ULONGLONG g_beat_ms = 0;
void* g_entity = nullptr;
double g_logged_pos[3] = {};
ULONGLONG g_local_log_ms = 0;
// Each body slot's player (docs/three-player.md, "Network"), for the [partner] log lines (each says its slot).
struct Seen {
    net::Pose pose;
    bool have = false;
    std::uint32_t logged_seq = 0;
    ULONGLONG log_ms = 0, recv_ms = 0;
    int player = -1;
};
Seen g_seen[bodies::kSlots];

// "slot 1 (the host)" / "slot 2 (guest 3)": who a [partner] line is about.
const char* SlotName(int slot, int player) {
    static char buf[bodies::kSlots][32];
    if (player == 0) std::snprintf(buf[slot], sizeof(buf[slot]), "slot %d (the host)", slot);
    else std::snprintf(buf[slot], sizeof(buf[slot]), "slot %d (guest %d)", slot, player);
    return buf[slot];
}

// The [3p] summary (docs/three-player.md, "Test plan"): every 10 s on each PC, while a session runs or a body is out
// (the one-PC F8 test), one header line (who this game is, the players, fps, bodies) and one line per body slot (who
// it shows, their newest pose's age, the body, what arrived from them by type and, on the host, what was relayed on).
// Reads only.
// What the mod's frame work costs (the low frame rate of 2026-12-21 22:55): each part's time, the slowest logged every 10 s.
struct PartTime {
    const char* name;
    double ms, worst;
};
PartTime g_parts[64];
int g_part_count = 0;
double Now() {
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f), QueryPerformanceCounter(&c);
    return double(c.QuadPart) * 1000.0 / double(f.QuadPart);
}
template <class F>
void Timed(const char* name, F&& f) {
    const double t0 = Now();
    f();
    const double ms = Now() - t0;
    int i = 0;
    while (i < g_part_count && g_parts[i].name != name) ++i;
    if (i == g_part_count) {
        if (g_part_count == std::size(g_parts)) return;
        g_parts[g_part_count++] = {name, 0, 0};
    }
    g_parts[i].ms += ms, g_parts[i].worst = std::max(g_parts[i].worst, ms);
}
void LogPartTimes(ULONGLONG now, unsigned long long frames) {
    static ULONGLONG s_ms = 0;
    static unsigned long long s_frames = 0;
    if (!s_ms) s_ms = now, s_frames = frames;
    if (now - s_ms < 10000 || frames == s_frames) return;
    const double n = double(frames - s_frames);
    s_ms = now, s_frames = frames;
    PartTime sorted[std::size(g_parts)];
    std::copy(g_parts, g_parts + g_part_count, sorted);
    std::sort(sorted, sorted + g_part_count, [](const PartTime& a, const PartTime& b) { return a.ms > b.ms; });
    std::string s;
    for (int i = 0; i < g_part_count && i < 6; ++i) {
        char b[80];
        std::snprintf(b, sizeof(b), "%s%s %.3f (worst %.1f)", i ? ", " : "", sorted[i].name, sorted[i].ms / n, sorted[i].worst);
        s += b;
    }
    LOG("[perf] the mod's work in ms a frame, slowest first: %s", s.c_str());
    for (int i = 0; i < g_part_count; ++i) g_parts[i].ms = g_parts[i].worst = 0;
}

void ThreePlayerLog(ULONGLONG now) {
    static ULONGLONG s_ms = 0;
    static std::uint64_t s_frames = 0;
    if (!s_ms) s_ms = now, s_frames = g_frames;
    if (now - s_ms < 10000) return;
    const double secs = static_cast<double>(now - s_ms) / 1000.0;
    const double fps = static_cast<double>(g_frames - s_frames) / secs;
    s_ms = now, s_frames = g_frames;
    session::Traffic traffic;
    session::TakeTraffic(&traffic);  // always taken: the counts are per 10 s
    const int bodies_now = game::BodyCount();
    if (!session::Active() && !bodies_now) return;
    const session::Status st = session::GetStatus();
    const int me = st.my_player;
    char roster[256] = "";
    int len = 0;
    for (int p = 0; p < session::kMaxPlayers && len < 200; ++p) {
        const session::Status::Player& pl = st.list[p];
        if (!pl.present) continue;
        len += std::snprintf(roster + len, sizeof(roster) - static_cast<std::size_t>(len), "%s%s%d%s", len ? ", " : "",
                             p == 0 ? "host/player " : "guest ", p == 0 ? 1 : p, pl.you ? " (you)" : "");
        if (!pl.you)
            len += std::snprintf(roster + len, sizeof(roster) - static_cast<std::size_t>(len), " (%s%s%u ms, %s)",
                                 pl.address.c_str(), pl.direct ? " " : "via the host, ", pl.rtt_ms,
                                 pl.has_char ? "character" : "no character");
    }
    char who[64];
    if (st.role == CoopRole::host) std::snprintf(who, sizeof(who), "the host (player 1)");
    else if (st.role == CoopRole::guest && me > 0) std::snprintf(who, sizeof(who), "guest %d (player %d)", me, me + 1);
    else if (st.role == CoopRole::guest) std::snprintf(who, sizeof(who), "a guest with no slot yet (not connected)");
    else std::snprintf(who, sizeof(who), "not in a session");
    // The shared floor: on the host the guests it serves; on a guest whether the host serves it.
    char floor_text[32] = "off";
    if (st.role == CoopRole::host) {
        const unsigned mask = session::FloorGuests();
        int fl = 0;
        for (int s = 1; s < session::kMaxPlayers; ++s)
            if (mask & (1u << s))
                fl += std::snprintf(floor_text + fl, sizeof(floor_text) - static_cast<std::size_t>(fl), "%s%d",
                                    fl ? "," : "guests ", s);
    } else if (session::FloorPartnerConnected()) {
        std::snprintf(floor_text, sizeof(floor_text), "with the host");
    }
    LOG("[3p] 10 s: this game is %s; link %s; players: %s; floor %s; %.1f fps; bodies %d", who,
        st.state == net::State::connected ? "connected" : st.state == net::State::failed ? "failed" : "not connected",
        len ? roster : "none", floor_text, fps, bodies_now);
    for (int slot = 1; slot <= bodies::kMaxBodies; ++slot) {
        const Seen& g = g_seen[slot];
        const int player = g.player;
        const bool body = puppet::HasBody(slot);
        if (player < 0 && !body) continue;
        char age[32], in[256] = "", relayed[256] = "";
        threep::FormatAge(g.recv_ms != 0, now - g.recv_ms, age, sizeof(age));
        if (player >= 0 && player < session::kMaxPlayers) {
            threep::FormatTypeCounts(traffic.in[player], in, sizeof(in));
            threep::FormatTypeCounts(traffic.relayed[player], relayed, sizeof(relayed));
        }
        LOG("[3p]   slot %d = %s: %s, last pose %s ago, body %s; in: %s%s%s", slot,
            player < 0 ? "nobody (an F8 stand-in)" : SlotName(slot, player),
            player >= 0 && session::PlayerConnected(player) ? "connected" : "not connected", age, body ? "yes" : "no",
            player >= 0 ? in : "-", st.role == CoopRole::host && player > 0 ? "; relayed to the other guests: " : "",
            st.role == CoopRole::host && player > 0 ? relayed : "");
    }
}

// Sends the local player's pose to the session and logs both players' poses (every 2 s while they change).
void SyncPlayers(ULONGLONG now) {
    gfxlog::SampleBackground(now);
    void* entity = game::LocalPlayerEntity();
    if (entity != g_entity) {
        LOG("[player] local player entity %p", entity);
        g_entity = entity;
        g_local_log_ms = 0;
    }
    const auto world = game::ReadGameState();
    const bool ready = orderlog::WorldReady(entity != nullptr, world.known, world.loading);
    net::Pose mine;
    game::WorldTransform t;
    // The title-room actor is temporary. Do not advertise it as a partner or teleport destination.
    if (ready && game::GetWorldTransform(entity, &t)) {
        mine.flags = net::Pose::kHasEntity;
        if (world.cutscene) mine.flags |= net::Pose::kInCutscene;
        for (int i = 0; i < 3; ++i) mine.pos[i] = t.pos[i];
        for (int i = 0; i < 9; ++i) mine.rot[i] = t.rot[i];
        game::WorldTransform vehicle{};
        std::array<float, 3> sway{};
        if (passenger::Sits(entity, &vehicle, &sway)) {
            mine.flags |= net::Pose::kSeated;
            mine.seat = passenger::OnTruck(vehicle.pos, vehicle.rot, t.pos, t.rot);
            for (int i = 0; i < 3; ++i) mine.seat.at[i] -= sway[i];
        }
    }
    mine.area = game::CurrentArea();
    const auto mode = solo::Rematch(mine.area, game::AreaReason()) ? solo::Mode::training
                      : world.known                                ? solo::FromState(world.lo, world.hi)
                                                                   : solo::Mode::shared;
    if (mode != solo::Mode::shared) mine.area = mode == solo::Mode::training ? solo::kPrivate : solo::kEncounter;
    if (static auto previous = solo::Mode::shared; previous != mode) {
        previous = mode;
        LOG("[solo] pose area %s", mode == solo::Mode::training ? "training" :
            mode == solo::Mode::encounter ? "encounter" : "shared");
    }
    if (static std::uint16_t s_area = net::kAreaUnknown; mine.flags && mine.area != s_area) {
        LOG("[area] you are in %s (%u) at %.1f %.1f %.1f; the game's reason %u, state bits %llX %llX", net::AreaName(mine.area), mine.area, mine.pos[0], mine.pos[1],
            mine.pos[2], game::AreaReason(), static_cast<unsigned long long>(world.lo), static_cast<unsigned long long>(world.hi));
        s_area = mine.area;
    }
    party::Tick(entity, world, mine, now);
    // Compare the position sent on the wire with the visible wheel freeze (#94).
    static bool tracking = false;
    static ULONGLONG until = 0, last = 0;
    static double previous[3]{};
    const bool valid = mine.flags && world.known && !world.loading && !world.cutscene && session::PartnerConnected();
    const bool wheel = valid && (world.lo & (1ull << 8));
    if (valid && (wheel || tracking || now < until)) {
        const bool changed = wheel != tracking;
        if (changed) until = wheel ? 0 : now + 500;
        if (changed || now - last >= 100) {
            double step = 0;
            for (int i = 0; i < 3; ++i) {
                const double delta = mine.pos[i] - previous[i];
                step += delta * delta;
                previous[i] = mine.pos[i];
            }
            LOG("[wheel] motion %s pos %.3f %.3f %.3f step %.3f m over %llu ms",
                wheel ? (changed ? "open" : "held") : (changed ? "release" : "after"),
                previous[0], previous[1], previous[2], changed && wheel ? 0.0 : std::sqrt(step),
                changed && wheel ? 0ull : now - last);
            last = now;
        }
    } else until = 0;
    tracking = wheel;
    game::AnimVars* anim = nullptr;
    static game::AnimVars s_anim;  // reused: no allocation per frame
    if (mine.flags && session::Active() && game::ReadAnimVars(entity, &s_anim)) anim = &s_anim;
    // One-frame pulses (docs/re/partner-actions-spec.md (5.1)): Step A, the bools that rose since the last tick;
    // Step B, the pulses DSPlayerState's flush carried out (the anim_flush hook, on a job thread, compares against
    // the entity given here). Both ORed until the next send.
    static net::RiseTracker s_rise_tracker;
    static game::TagWatch s_my_tags;  // the same pick-up tags on your own player, for comparison with the body's
    game::SetPulseEntity(session::Active() ? entity : nullptr);
    net::PulseSet rises{};
    const unsigned tick_rises = anim ? s_rise_tracker.Update(anim->types.data(), anim->values.data(),
                                                             anim->values.size(), anim->hash, &rises)
                                     : 0;
    const unsigned flush_pulses = game::TakeFlushPulses(&rises);
    if (session::Active()) session::NotePulseCapture(tick_rises, flush_pulses);
    if (flush_pulses && anim && session::PartnerConnected() && !s_my_tags.Active()) s_my_tags.Start(now);
    s_my_tags.Tick("you", entity, now);
    static game::MeleeWatch s_my_melee;
    if constexpr (kDevTools)
        if (anim) s_my_melee.Tick("you", entity, *anim, net::PulseSetHas(rises, melee::kRewind), now);
    static game::WindWatch s_my_wind;
    if constexpr (kDevTools)
        if (anim) s_my_wind.Tick("you", entity, *anim, now);
    if (anim) handprobe::NoteRises(rises, anim->hash, now);
    session::PublishLocalPose(mine, anim, &rises);

    if (mine.flags && now - g_local_log_ms >= 2000) {
        const double dx = mine.pos[0] - g_logged_pos[0], dy = mine.pos[1] - g_logged_pos[1], dz = mine.pos[2] - g_logged_pos[2];
        if (!g_local_log_ms || dx * dx + dy * dy + dz * dz >= 0.25 * 0.25) {
            g_local_log_ms = now;
            for (int i = 0; i < 3; ++i) g_logged_pos[i] = mine.pos[i];
            LOG("[player] pos %.2f %.2f %.2f  facing %.2f %.2f", mine.pos[0], mine.pos[1], mine.pos[2], mine.rot[3], mine.rot[4]);
        }
    }

    // The local player's Odradek scans, counted every frame (a scan's state lasts about a second).
    std::uint8_t scans = 0;
    std::int32_t scan_yaw = -1;
    const bool have_scans = entity && game::CountScans(entity, &scans, &scan_yaw);
    if (have_scans) scanprobe::NoteScans(scans);
    if constexpr (kDevTools)
        if (have_scans) footprints::NoteScans(scans);
    // What the local player wears, for the partner's copy of this body (not every frame: it rarely changes).
    static ULONGLONG s_gear_ms = 0;
    if (session::Active() && now - s_gear_ms >= 100) {
        s_gear_ms = now;
        net::Gear gear;
        static_assert(net::Gear::kColours == bodies::kSuitColourChoices);
        gear.colour = game::SuitChoice();
        game::BootsState boots;
        if (entity && game::ReadBoots(entity, &boots)) {
            gear.flags |= net::Gear::kHasBoots;
            gear.boots = boots.target;
            gear.shoe_hide = boots.shoe_hide;
        }
        bool up = false;
        std::uint8_t type = 0;
        if (entity && game::ReadHood(entity, &up, &type) && type < 128) {
            gear.flags |= net::Gear::kHasHood;
            gear.hood_up = up, gear.hood_type = type;
            if constexpr (kDevTools) game::NoteOwnMask(entity);
        }
        if (have_scans) {
            gear.flags |= net::Gear::kHasOdradek;
            gear.scans = scans;
            if (scan_yaw >= 0) gear.flags |= net::Gear::kHasScanDir, gear.scan_yaw = static_cast<std::uint16_t>(scan_yaw);
        }
        game::Look look;
        if (entity && game::ReadLook(entity, &look)) {
            gear.flags |= net::Gear::kHasLook;
            gear.suit = look.suit, gear.camo = look.camo, gear.hair = look.hair, gear.skeleton = look.skeleton;
        }
        if (entity && game::ReadSuitLights(entity, &gear.suit_light, &gear.battery_light)) gear.flags |= net::Gear::kHasLights;
        if (entity && game::EquipmentShown(entity, &gear.equip_shown)) {
            gear.flags |= net::Gear::kHasShown;
            gear.equip_shown |= game::ToolsInHand(entity) << net::Gear::kToolShift;
            std::uint32_t parts = 0;  // the Strand's visible parts (in the hand, aimed, stretched)
            if ((gear.equip_shown & (1u << net::Gear::kToolShift)) && game::StrandParts(entity, &parts))
                gear.equip_shown |= net::Gear::kStrandPartsKnown | ((parts & 7u) << net::Gear::kStrandPartShift);
            if (game::PrivateRoom(game::ReadGameState())) gear.equip_shown |= net::Gear::kInRoom;
            if (have_scans && game::FlashlightOn()) {
                gear.equip_shown |= net::Gear::kFlashlight;
                std::int32_t yaw = -1;
                std::int8_t pitch = 0;
                // The light's aim wins over the scan direction, which stays set after the first scan (the owner, test
                // 19:37 2026-12-22: the copy's light still pointed where the body faced; the aim was never sent).
                if (game::FlashlightAim(&yaw, &pitch))
                    gear.flags |= net::Gear::kHasScanDir, gear.scan_yaw = static_cast<std::uint16_t>(yaw), gear.light_pitch = pitch;
            }
            gear.held_weapon = game::HeldWeaponId(entity);
            game::LogAnchorAim(entity);
            shotprobe::NoteHeld(gear.held_weapon, entity);
            static std::uint32_t s_shown_logged = ~0u;  // logged when it changes (the canteen shows while drinking)
            if (gear.equip_shown != s_shown_logged) s_shown_logged = gear.equip_shown, game::LogEquipmentShown(gear.equip_shown);
        }
        game::EquipLights equip;
        if (entity && game::ReadEquipLights(entity, &equip)) {
            gear.flags |= net::Gear::kHasEquip;
            gear.exo = equip.exo, gear.exo_light = equip.exo_light, gear.mask_light = equip.mask_light;
            gear.mask_open = equip.mask_open;
            gear.exo_wear = equip.exo_wear, gear.mask_wear = equip.mask_wear;
        }
        session::PublishLocalGear(gear);
    }
    // Your worn parts (issue #36): for the partner's copy of you and for your test copies. Every 100 ms.
    static ULONGLONG s_worn_ms = 0;
    if (entity && now - s_worn_ms >= 100) {
        s_worn_ms = now;
        net::Worn worn;
        net::MeshSet meshes;
        if (puppet::ReadWorn(entity, &worn, &meshes)) {
            net::WornPart as;
            if (castload::WornCharacter(&as.guid, &as.pieces)) {
                as.flags = net::WornPart::kCharacter;
                if (worn.parts.size() >= net::kMaxWornParts) worn.parts.pop_back();
                worn.parts.insert(worn.parts.begin(), as);
            }
            if (session::Active()) session::PublishLocalWorn(worn, meshes);
            puppet::SetWorn(0, nullptr, &worn);
            static std::size_t s_worn_logged = ~std::size_t{0};
            static int s_worn_logs = 0;
            if (worn.parts.size() != s_worn_logged && s_worn_logs < 20) {
                ++s_worn_logs, s_worn_logged = worn.parts.size();
                LOG("[worn] you wear %zu part(s) the copies are sent", worn.parts.size());
            }
        }
    }
    // Shared floor cargo: polled before the local cargo is read and sent, so a piece picked up off the shared floor is
    // claimed before the cargo message shows it in your hands (docs/re/floor-cargo-spec.md (7)).
    floor::Tick(entity, now);
    sharedcargo::Tick(entity, now);  // shared order cargo (order_cargo=1): after the floor, which leaves those pieces alone
    pickups::Tick(entity, now);
    enemies::Tick(entity, now);
    feed::Tick(entity != nullptr);
    steam::Tick();
    if (entity && !game::ReadGameState().loading) music::Tick();
    else music::Loading();
    storage::Tick(entity, now);
    posts::Tick(entity, now);
    if (entity) weather::Tick(now);
    qpid::Tick(now, entity);
    orderpicks::Tick(now, entity);
    handprobe::NoteYou(entity);
    scenelog::Tick(entity, now);
    sceneplay::Tick(entity, now);
    Timed("worldsync", [&] { worldsync::Tick(now); });
    Timed("constructprobe", [&] { constructprobe::Tick(entity, now); });
    Timed("stationprobe", [&] { stationprobe::Tick(entity, now); });
    if constexpr (kDevTools) Timed("stationstock", [&] { stationstock::Tick(entity && !game::ReadGameState().loading, now); });
    Timed("fxprobe", [&] { fxprobe::Tick(entity, now); });
    Timed("worldlog", [&] { worldlog::Tick(entity, now); });
    markers::Tick(now, entity && !game::ReadGameState().loading);  // the others, their markers and routes on the map
    if (entity) Timed("guard", [&] { game::GuardEquipment(&puppet::IsCopyPart); });  // #80: a copy's BB pod takes your held item
    if (entity) {  // the copies' far sounds are dropped against your position (#60, mute.cpp)
        game::WorldTransform me{};
        if (game::GetWorldTransform(entity, &me)) game::SetSoundListener(me.pos);
        static unsigned long long s_sound_log = 0;
        if (now - s_sound_log >= 60000 && game::SoundsDropped()) {
            s_sound_log = now;
            LOG("[sound] the copies' sounds so far: %u played (within 40 m), %u dropped (farther)", game::SoundsPlayed(),
                game::SoundsDropped());
        }
    }
    {  // world events (net/events.hpp): earthquakes and vehicles
        static std::vector<session::PartnerEvent> events;
        events.clear();
        hazards::Tick(ready && mine.flags==net::Pose::kHasEntity && !world.cutscene && !game::PrivateRoom(world),
                      mine.pos,(world.hi&(1ull<<17))!=0,now);
        session::TakePartnerEvents(&events);
        for (const session::PartnerEvent& pe : events) {
            if (pe.event.kind==net::EventKind::world && pe.event.flag==hazards::kFlag) {
                hazards::Receive(pe.player,pe.event,now);
            } else if (pe.event.kind==net::EventKind::world &&
                       (pe.event.flag==nativehaz::fire || pe.event.flag==nativehaz::water)) {
                nativehaz::Receive(pe.player,pe.event);
            } else if (pe.event.kind==net::EventKind::world && pe.event.flag==slides::flag) {
                slides::Receive(pe.player,pe.event);
            } else if (pe.event.kind == net::EventKind::vehicle) {
                vehicleprobe::Apply(pe.player, pe.event);
            } else if (pe.event.kind == net::EventKind::quake || pe.event.kind == net::EventKind::far_quake) {
                quakeprobe::Apply(pe.player, pe.event);
            } else if (pe.event.kind == net::EventKind::gun_case) {
                gunbox::Apply(pe.player, pe.event, now);
            } else if (pe.event.kind == net::EventKind::power) {
                abilities::Apply(pe.player, pe.event, now);
            } else if (pe.event.kind == net::EventKind::travel) {
                travel::Apply(pe.player, pe.event, now);
            } else if (pe.event.kind == net::EventKind::animal) {
                animals::Apply(pe.player, pe.event, now);
            } else if (pe.event.kind == net::EventKind::place) {
                places::Apply(pe.player, pe.event, now);
            } else if (pe.event.kind == net::EventKind::swarm) {
                creatures::Apply(pe.player, pe.event);
            }
        }
    }
    Timed("vehicleprobe", [&] { vehicleprobe::Tick(entity, now); });
    Timed("truckguns", [&] { truckguns::Tick(now); });
    passenger::Tick(ready ? entity : nullptr, now);
    Timed("signprobe", [&] { signprobe::Tick(entity, now); });
    Timed("featureprobe", [&] { featureprobe::Tick(entity, now); });
    quakeprobe::Tick(now);
    Timed("animals", [&] { animals::Tick(entity, game::ReadGameState().loading, now); });
    Timed("combatprobe", [&] { combatprobe::Tick(entity, now); });
    Timed("inspector", [&] { inspector::Tick(entity, now); });
    if constexpr (kDevTools) separate::Tick(entity, world, now);
    travel::Tick(entity, world, now);
    Timed("places", [&] { places::Tick(entity, world, now); });
    Timed("teleport", [&] { teleport::Tick(entity); });
    Timed("powers", [&] { powers::Tick(entity); });
    Timed("characters", [&] { characters::Tick(entity); });
    Timed("castload", [&] { castload::Tick(entity); });
    Timed("perks", [&] { perks::Tick(ready ? entity : nullptr, now); });
    game::GlowMended(ready ? entity : nullptr, now);
    if (bodyparts::kShowTab) Timed("bodyparts", [&] { bodyparts::Tick(entity); });
    Timed("gear", [&] { game::PullWornGear(entity); });
    voice::Tick(entity);
    Timed("skinprobe", [&] { skinprobe::Tick(entity, now); });
    Timed("handinprobe", [&] { handinprobe::Tick(now); });
    Timed("suits", [&] { suits::Tick(entity); });
    // Your player's damage handlers are wrapped once per player entity: for the log (#47) and for God mode (overlay, testing).
    static void* god_entity = nullptr;
    if (entity && entity != god_entity && !world.loading) {
        god_entity = entity;
        LOG("[god] wrapping your player's damage handlers: %d slots", game::WrapPlayerDamage(entity));
    }
    Timed("shots", [&] { shots::Tick(now); });
    Timed("hits", [&] { partnerhits::Tick(entity, now); });
    Timed("throws", [&] { throws::Tick(now); });
    if constexpr (kDevTools) Timed("specials", [&] { specials::Tick(entity, now); });
    Timed("decoys", [&] { decoys::Tick(entity, now); });
    Timed("creatures", [&] { creatures::Tick(entity, game::ReadGameState().loading, now); });
    Timed("hookline", [&] { hookline::Tick(entity, now); });
    if constexpr (kDevTools) Timed("swarmtargets", [&] { swarmtargets::Tick(entity, now); });
    if constexpr (kDevTools) Timed("footprints", [&] { footprints::Tick(entity, game::ReadGameState().loading, now); });
    if constexpr (kDevTools) Timed("petcat", [&] { petcat::Tick(entity, game::ReadGameState().loading, now); });
    Timed("watchers", [&] { watchers::Tick(entity, now); });
    if constexpr (kDevTools) Timed("grabhunters", [&] { grabhunters::Tick(entity, game::ReadGameState().loading, now); });
    Timed("gunbox", [&] { gunbox::Tick(now); });
    Timed("clock", [&] { clock::Tick(entity, now); });
    {  // other players' repair sprays on your cargo (issue #28)
        std::vector<net::Repair> repairs;
        session::TakeRepairs(&repairs);
        if (entity && !repairs.empty()) game::ApplyRepairs(entity, repairs);
    }
    worldslot::Tick();
    Timed("visit", [&] { visit::Tick(now, ready, world.cutscene); });
    Timed("worldcheck", [&] { worldcheck::Tick(now, ready); });
    Timed("orderlog", [&] { orderlog::Tick(now, orderlog::CanSync(ready, world.cutscene, world.lo), ready); });
    if (ready) Timed("score", [&] { score::Tick(now); });
    Timed("likes", [&] { likes::Tick(ready, ready && !world.cutscene, now); });
    Timed("cargotable", [&] { cargotable::Tick(entity, ready, now); });
    // What the local player carries (every 250 ms): sent to the partner; logged when it changes (at most 30 times).
    static ULONGLONG s_cargo_ms = 0;
    static net::Cargo s_cargo_logged;
    static int s_cargo_logs = 0;
    if (entity && now - s_cargo_ms >= 250) {
        s_cargo_ms = now;
        net::Cargo cargo;
        if (game::ReadCarried(entity, &cargo)) {
            if (session::Active()) session::PublishLocalCargo(cargo);
            if (!cargo.SameAs(s_cargo_logged) && s_cargo_logs < 30) {
                ++s_cargo_logs;
                game::LogCargo("you", cargo);
                if (s_cargo_logs <= 10) game::LogCarriedRecords(entity);
                s_cargo_logged = cargo;
            }
            puppet::SetCargo(0, nullptr, &cargo);
        }
        net::Backpack backpack;  // and the backpack's look, the same way
        static net::Backpack s_backpack_logged;
        static int s_backpack_logs = 0;
        if (game::ReadBackpack(entity, &backpack)) {
            if (session::Active()) session::PublishLocalBackpack(backpack);
            if (!backpack.SameAs(s_backpack_logged) && s_backpack_logs < 30) {
                ++s_backpack_logs;
                LOG("[backpack] yours: %zu cell(s), accessories %u/%u, colour %.0f, rain cover %u (level %u)",
                    backpack.cells.size(), backpack.accessory[0], backpack.accessory[1], backpack.colour,
                    backpack.rain_on, backpack.rain_level);
                s_backpack_logged = backpack;
            }
            puppet::SetBackpack(0, nullptr, &backpack);
        }
        net::Dirt dirt;  // and the suit's dirt
        static net::Dirt s_dirt_logged;
        static int s_dirt_logs = 0;
        if (game::ReadDirt(entity, &dirt)) {
            if (session::Active()) session::PublishLocalDirt(dirt);
            if (!dirt.SameAs(s_dirt_logged) && s_dirt_logs < 30) {
                ++s_dirt_logs;
                static const char* const kNames[net::kDirtTypes] = {"water", "sand", "soot", "mud", "nokill", "blood",
                                                                    "tar", "snow", "hand", "fire", "burnt", "11"};
                char line[512] = "";
                std::size_t at = 0;
                for (std::size_t ty = 0; ty < net::kDirtTypes && at < sizeof(line) - 40; ++ty) {
                    int sum = 0, top = 0;
                    for (std::size_t s = 0; s < net::kDirtSpheres; ++s)
                        sum += dirt.level[ty][s], top = dirt.level[ty][s] > top ? dirt.level[ty][s] : top;
                    if (top) at += std::snprintf(line + at, sizeof(line) - at, " %s %d/%d", kNames[ty],
                                                 sum / static_cast<int>(net::kDirtSpheres), top);
                }
                LOG("[dirt] yours: mask %03X;%s", dirt.Mask(), at ? line : " clean");
                s_dirt_logged = dirt;
            }
            puppet::SetLocalDirt(dirt);
        }
    }
    // Every other player, each into the body slot that shows them (bodies::SlotOfPlayer): on the host guest N is slot
    // N; on a guest the host is slot 1 and the other guests follow. Two players: slot 1 only, as before.
    const int me = session::Active() && session::MyPlayer() >= 0 ? session::MyPlayer() : 0;
    static puppet::PartnerIn s_in[bodies::kSlots];
    static net::Pose s_pose[bodies::kSlots];
    static net::AnimBlock s_their_anim[bodies::kSlots];
    static net::Gear s_gear[bodies::kSlots];
    for (int slot = 0; slot < bodies::kSlots; ++slot) s_in[slot] = {};
    for (int player = 0; player < session::kMaxPlayers; ++player) {
        const int slot = bodies::SlotOfPlayer(player + 1, me + 1);
        if (!slot) continue;
        puppet::PartnerIn& in = s_in[slot];
        in.player = player;
        in.connected = session::PlayerConnected(player);
        static net::Cargo s_partner_logged[bodies::kSlots];  // their cargo, logged when it changes, shown on their body
        static int s_partner_logs[bodies::kSlots] = {};
        net::Cargo theirs;
        if (session::TakePartnerCargo(player, &theirs)) {
            if (!theirs.SameAs(s_partner_logged[slot]) && s_partner_logs[slot] < 30) {
                ++s_partner_logs[slot];
                game::LogCargo(SlotName(slot, player), theirs);
                s_partner_logged[slot] = theirs;
            }
            puppet::SetCargo(slot, &theirs, nullptr);
        }
        net::Backpack their_backpack;
        if (session::TakePartnerBackpack(player, &their_backpack)) puppet::SetBackpack(slot, &their_backpack, nullptr);
        net::Worn their_worn;
        if (session::TakePartnerWorn(player, &their_worn)) puppet::SetWorn(slot, &their_worn, nullptr);
        if (session::TakePartnerPose(player, &s_pose[slot], &s_their_anim[slot])) in.pose = &s_pose[slot], in.anim = &s_their_anim[slot];
        if (session::TakePartnerGear(player, &s_gear[slot])) in.gear = &s_gear[slot];
    }
    Timed("puppet", [&] { puppet::Tick(now, entity, s_in, g_debug_keys); });
    Timed("dress", [&] { castload::DressBodies(entity); });
    Timed("faces", [&] { faces::Tick(entity); });
    nametag::Tick(world, mine, have_scans ? scans : -1, scan_yaw, now);
    for (int slot = 1; slot <= bodies::kMaxBodies; ++slot) {
        const puppet::PartnerIn& in = s_in[slot];
        Seen& g = g_seen[slot];
        if (in.player != g.player) g = Seen{}, g.player = in.player;
        if (in.pose) {
            const net::Pose& p = *in.pose;
            if (me == 0) floor::NoteGuestPose(in.player, p);       // host: every guest's floor view follows its guest
            else if (in.player == 0) floor::NotePartnerPose(p);    // guest: the host
            if (p.flags & net::Pose::kHasEntity) enemies::NotePartnerPos(in.player, p.pos);
            const std::uint8_t has = net::Pose::kHasEntity, cut = net::Pose::kInCutscene;
            if (!g.have || (p.flags & has) != (g.pose.flags & has))
                LOG("[partner] %s %s", SlotName(slot, in.player),
                    (p.flags & has) ? "has a character" : "has no character (loading)");
            if (g.have && (p.flags & cut) != (g.pose.flags & cut))
                LOG("[partner] %s %s", SlotName(slot, in.player), (p.flags & cut) ? "is in a cutscene" : "left the cutscene");
            g.pose = p;
            g.recv_ms = now;
            if (!g.have) g.logged_seq = p.seq, g.log_ms = now;
            g.have = true;
        }
        if (g.have && now - g.log_ms >= 2000) {
            if (now - g.recv_ms > 2000) {
                LOG("[partner] %s: no poses for %llu s", SlotName(slot, in.player), (now - g.recv_ms) / 1000);
                g.have = false;
            } else if (g.pose.flags) {
                LOG("[partner] %s pos %.2f %.2f %.2f  facing %.2f %.2f  (%u poses in %llu s)", SlotName(slot, in.player),
                    g.pose.pos[0], g.pose.pos[1], g.pose.pos[2], g.pose.rot[3], g.pose.rot[4], g.pose.seq - g.logged_seq,
                    (now - g.log_ms) / 1000);
            }
            g.logged_seq = g.pose.seq;
            g.log_ms = now;
        }
    }
}

void Tick() {
    const ULONGLONG now = GetTickCount64();
    crashlog::NoteFrame();
    if (!g_game_thread) {
        g_game_thread = GetCurrentThreadId();
        g_beat_ms = now;
        LOG("[frame] first tick on game thread %lu", g_game_thread);
    } else if (GetCurrentThreadId() != g_game_thread) {
        return;  // not expected (the probe never saw it); keep the tick on one thread
    }
    ++g_frames;
    if (now - g_beat_ms >= kHeartbeatMs) {
        LOG("[frame] %llu frames in the last %llu s (%llu in all)", g_frames - g_frames_at_beat, (now - g_beat_ms) / 1000,
            g_frames);
        g_frames_at_beat = g_frames;
        g_beat_ms = now;
    }
    Timed("all", [&] {
        Timed("trace", [&] { trace::Tick(now); });
        SyncPlayers(now);
        ThreePlayerLog(now);
    });
    LogPartTimes(now, g_frames);
}

void __fastcall SetMarkerDetour(void* self, int marker, void* token) {
    if (marker == kSimulationStart) Tick();
    g_set_marker(self, marker, token);
}

}  // namespace

bool Install(bool debug_keys) {
    g_debug_keys = debug_keys;
    return hooks::Create("low_latency_set_marker", game::Get().low_latency_set_marker, &SetMarkerDetour, &g_set_marker);
}

}  // namespace ds2coop::frame
