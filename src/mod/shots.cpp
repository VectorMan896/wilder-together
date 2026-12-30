#include "mod/shots.hpp"

#include <windows.h>
#include <xaudio2.h>
#include "mod/shotcue.hpp"

#include <array>
#include <string>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "mod/bodies_logic.hpp"
#include "mod/game.hpp"
#include "mod/log.hpp"
#include "mod/selfcheck.hpp"
#include "mod/session.hpp"
#include "mod/truckguns.hpp"
#include "mod/specials.hpp"
#include "mod/weapons.hpp"

namespace ds2coop::shots {
namespace {

constexpr std::size_t kRecord = 0x120;
constexpr int kMaxLogged = 120;
constexpr double kNearM = 30.0;  // a shot starting farther from the shooter's copy is not fired (the copy is elsewhere)

std::unordered_map<std::uint32_t, unsigned> g_kinds;  // (player, gun) -> bullets received
int g_logged = 0;
unsigned g_fired = 0;
bool g_replay = true;  // off after a fault
unsigned long long g_summary_ms = 0;
thread_local bool t_replaying = false;
bool g_audio = true;

// Owned for the process lifetime like the other mod services. Lazy initialization
// keeps the output device closed in solo play. No files or network-supplied audio.
struct CuePlayer {
    shotcue::Clip clip{};
    IXAudio2* engine = nullptr;
    IXAudio2MasteringVoice* master = nullptr;
    IXAudio2SourceVoice* voices[8]{};
    unsigned long long last[4]{};
    unsigned reports = 0;

    bool Init() {
        auto dll = LoadLibraryExW(L"xaudio2_9.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        using Create = HRESULT(WINAPI*)(IXAudio2**, UINT32, XAUDIO2_PROCESSOR);
        auto create = dll ? reinterpret_cast<Create>(GetProcAddress(dll, "XAudio2Create")) : nullptr;
        if (!create || FAILED(create(&engine, 0, XAUDIO2_DEFAULT_PROCESSOR)) ||
            FAILED(engine->CreateMasteringVoice(&master))) return false;
        shotcue::Generate(clip);
        WAVEFORMATEX fmt{WAVE_FORMAT_PCM, 2, shotcue::rate, shotcue::rate*4, 4, 16, 0};
        for (auto& voice : voices)
            if (FAILED(engine->CreateSourceVoice(&voice, &fmt))) return false;
        return true;
    }

    void Play(int player, const net::Shot& shot, unsigned long long now) {
        if (!g_audio || player < 0 || player >= 4 || now - last[player] < 35) return;
        game::WorldTransform ear{};
        if (!game::GetWorldTransform(game::LocalPlayerEntity(), &ear)) return;
        double sq = 0, side = 0;
        for (int i = 0; i < 3; ++i) {
            const auto delta = shot.Start(i) - ear.pos[i];
            sq += delta * delta;
            side += delta * ear.rot[i];
        }
        const double distance = std::sqrt(sq);
        const float gain = shotcue::Gain(distance);
        if (!gain || !std::isfinite(side)) return;
        if (!engine && !Init()) {
            g_audio = false;
            LOG("[shot-audio] output unavailable");
            return;
        }
        const float pan = float(std::clamp(side / std::max(1., distance), -.75, .75));
        const float mix[2] = {gain * std::sqrt(1.f-pan), gain * std::sqrt(1.f+pan)};
        for (auto* voice : voices) {
            XAUDIO2_VOICE_STATE state{};
            voice->GetState(&state, XAUDIO2_VOICE_NOSAMPLESPLAYED);
            if (state.BuffersQueued) continue;
            XAUDIO2_BUFFER buffer{};
            buffer.Flags = XAUDIO2_END_OF_STREAM;
            buffer.AudioBytes = sizeof(clip);
            buffer.pAudioData = reinterpret_cast<const BYTE*>(clip.data());
            if (FAILED(voice->SetChannelVolumes(2, mix)) || FAILED(voice->Start()) ||
                FAILED(voice->SubmitSourceBuffer(&buffer))) {
                LOG("[shot-audio] submission failed");
                return;
            }
            last[player] = now;
            if (++reports <= 20) LOG("[shot-audio] queued player %d at %.1f m", player + 1, distance);
            return;
        }
    }
};
CuePlayer g_cues;

}  // namespace

void EnableAudio(bool enabled) { g_audio = enabled; }
bool Replaying() { return t_replaying; }

bool ReadShot(const void* record, net::Shot* out) {
    std::array<std::uint8_t, kRecord> b{};
    if (!game::ReadMemory(record, b.data(), kRecord)) return false;
    net::Shot& s = *out;
    std::memcpy(s.head.data(), b.data() + net::kShotHead, net::kShotHeadSize);
    std::memcpy(s.body.data(), b.data() + net::kShotBody, net::kShotBodySize);
    for (int i = 0; i < 3; ++i)
        if (!std::isfinite(s.Start(i)) || !std::isfinite(s.Velocity(i))) return false;
    return true;
}

void OnYourBullet(const void* record) {
    if (net::Shot s; ReadShot(record, &s)) session::QueueShot(s);
}

namespace {

// Fires a partner's bullet in this world from their copy: a fresh record (the game's constructor), the sender's data
// written over it (all but the pointers), the copy as shooter (its object reference, entity +0x20, as the record copy
// sets one), added with DSBulletSystem's add-a-bullet, then the record's references released as the game's own
// bullet site does. The game draws the tracer and runs the hits.
const char* Replay(const net::Shot& s, void* body) {
    const game::Addresses& g = game::Get();
    if (!g.bullet_make || !g.bullet_add || !g.ref_link || !g.ref_release) return "not fired: a game function was not found";
    using Make = void(__fastcall*)(void*);
    using Add = std::uint64_t(__fastcall*)(void*, const void*);
    using Ref = void(__fastcall*)(void*);
    alignas(16) std::uint8_t rec[kRecord + 0x20] = {};
    bool ok = false;
    t_replaying = true;
    __try {
        reinterpret_cast<Make>(g.bullet_make)(rec);
        std::memcpy(rec + net::kShotHead, s.head.data(), net::kShotHeadSize);
        std::memcpy(rec + net::kShotBody, s.body.data(), net::kShotBodySize);
        void* shooter = static_cast<char*>(body) + 0x20;
        std::memcpy(rec + 0x08, &shooter, sizeof(shooter));
        reinterpret_cast<Ref>(g.ref_link)(rec + 0x08);
        reinterpret_cast<Add>(g.bullet_add)(nullptr, rec);
        reinterpret_cast<Ref>(g.ref_release)(rec + 0x48);
        reinterpret_cast<Ref>(g.ref_release)(rec + 0x28);
        reinterpret_cast<Ref>(g.ref_release)(rec + 0x08);
        ok = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    t_replaying = false;
    if (!ok) {
        g_replay = false;
        return "FAULT firing it: bullet replay off for this game run";
    }
    return kFired;
}

// The copy's own gun plays the shot as the game does when its player fires (DSGunBehaviorComponent's fire step,
// vtable +0x148 = 0x1FF2D90: +0x160 muzzle effect, +0x168 fire sound, +0x170 bullets; docs/re/gun-shots.md "Real fire
// effect and sound"). Only the first two here: the bullets come from the sender's data (Replay). For the repair spray
// (DSSprayBehaviorComponent) +0x160 starts its looping spray effect and +0x168 does nothing.
constexpr std::uint16_t kRepairSprayGun = 121;
bool CallFireEffects(void* comp) {
    using Fn = void(__fastcall*)(void*);
    __try {
        void* const* vt = *static_cast<void* const* const*>(comp);
        reinterpret_cast<Fn>(vt[0x160 / 8])(comp);
        reinterpret_cast<Fn>(vt[0x168 / 8])(comp);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool CallSprayStop(void* comp) {
    using Fn = void(__fastcall*)(void*);
    __try {
        reinterpret_cast<Fn>(game::Get().spray_stop)(comp);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool g_effects = true;  // off after a fault
int g_effect_logs = 0;
// A partner's spray running on their copy's spray gun, stopped when their spray shots stop.
struct Spray {
    void* comp = nullptr;
    unsigned long long last_ms = 0;
};
Spray g_sprays[4];

// The copy's gun of this shot and its behaviour component, or null.
void* CopyGunBehavior(int slot, std::uint16_t gun) {
    void* weapon = game::BodyGun(slot, gun);
    return weapon ? game::FindComponentKindOf(weapon, ".?AVDSWeaponBehaviorComponent@@") : nullptr;
}

void StopSprays(unsigned long long now) {
    for (int slot = 0; slot < 4; ++slot) {
        Spray& sp = g_sprays[slot];
        if (!sp.comp || now - sp.last_ms < 400) continue;
        // Only while the gun is still there (a removed gun took its effect with it).
        const bool alive = CopyGunBehavior(slot, kRepairSprayGun) == sp.comp;
        const bool ok = alive && game::Get().spray_stop && CallSprayStop(sp.comp);
        if (g_effect_logs < 60) {
            ++g_effect_logs;
            LOG("[shots] body %d's spray %s", slot, ok ? "stopped" : alive ? "could not be stopped" : "gun gone");
        }
        sp = {};
    }
}

}  // namespace

const char* FireFrom(const net::Shot& s, void* shooter, void* weapon) {
    if (!g_replay) return "not fired (bullet replay off)";
    void* comp = g_effects ? game::FindComponentKindOf(weapon, ".?AVDSWeaponBehaviorComponent@@") : nullptr;
    if (comp && !CallFireEffects(comp)) g_effects = false;
    return Replay(s, shooter);
}

bool FireEffects(int slot, std::uint16_t gun) {
    void* comp = g_effects ? CopyGunBehavior(slot, gun) : nullptr;
    if (comp && !CallFireEffects(comp)) comp = nullptr, g_effects = false;
    return comp != nullptr;
}

void Tick(unsigned long long now) {
    std::vector<session::PartnerShot> in;
    session::TakePartnerShots(&in);
    const int me = session::MyPlayer();
    for (const session::PartnerShot& p : in) {
        const net::Shot& s = p.shot;
        if (truckguns::Mounted(s.Gun())) {  // out of their truck, not out of their hands
            truckguns::Shot(p.player, s);
            continue;
        }
        ++g_kinds[static_cast<std::uint32_t>(p.player) << 16 | s.Gun()];
        // Session players count from 0 (the host), body slots from the 1-based player numbers (frame.cpp).
        const int slot = me >= 0 ? bodies::SlotOfPlayer(p.player + 1, me + 1) : 0;
        void* body = slot > 0 ? game::BodyInSlot(slot) : nullptr;
        double gap = -1.0;
        game::WorldTransform wt{};
        if (body && game::GetWorldTransform(body, &wt)) {
            gap = 0;
            for (int i = 0; i < 3; ++i) gap += (s.Start(i) - wt.pos[i]) * (s.Start(i) - wt.pos[i]);
            gap = std::sqrt(gap);
        }
        const char* what;
        if (!g_replay) what = "not fired (bullet replay off)";
        else if (gap < 0) what = "not fired: no copy of that player here";
        else if (gap > kNearM) what = "not fired: it starts too far from their copy";
        else if (const game::GameState gs = game::ReadGameState(); gs.cutscene || gs.loading) what = "not fired: a cutscene or loading";
        else {
            // The copy's own gun: muzzle effect and the game's fire sound (or the spray's effect).
            void* comp = g_effects ? CopyGunBehavior(slot, s.Gun()) : nullptr;
            const bool spray = s.Gun() == kRepairSprayGun || (comp && game::IsClass(comp, "DSSprayBehaviorComponent"));
            bool effects = false;
            if (comp) {
                effects = CallFireEffects(comp);
                void* spray_fx = nullptr;
                game::ReadMemory(static_cast<char*>(comp) + 0x6F8, &spray_fx, sizeof(spray_fx));
                if (!effects) g_effects = false;
                if (g_effect_logs < 60) {
                    ++g_effect_logs;
                    LOG("[shots] player %d's gun %u on their copy (%s): %s", p.player, s.Gun(), game::ClassName(comp),
                        !effects ? "FAULT playing its fire effects: off for this game run"
                        : spray ? (spray_fx ? "spray effect on" : "spray effect did not start")
                                : "muzzle effect and fire sound played");
                }
            }
            if (spray) {
                // The spray's bullets drew as a projectile (2026-12-19); the repair itself is synced on its own (floor
                // wear, cargo.cpp ApplyRepairs), so only the effect is shown.
                what = effects ? "spray shown on their copy's spray gun" : "spray: no spray gun on their copy";
                if (effects && slot >= 0 && slot < 4) g_sprays[slot] = {comp, now};
            } else {
                what = Replay(s, body);
                if (g_replay) {
                    ++g_fired;
                    if (!effects) g_cues.Play(p.player, s, now);  // the generated cue only without the real sound
                }
            }
        }
        if (gap >= 0 && s.Gun() != kRepairSprayGun && (session::ReadParty(p.player).pose.flags & net::Pose::kSeated)) {  // out of a vehicle (public #49)
            const bool fired = std::strcmp(what, kFired) == 0;
            selfcheck::Auto("ride-shots", fired, "player %d shot from a vehicle, gun %u, %.1f m from their copy: %s", p.player + 1, s.Gun(), gap, what);
            if (fired) selfcheck::Ask("ride-shots", "%s is shooting from a vehicle: do you see and hear the shots?", session::DisplayName(p.player).c_str());
        }
        if (std::strcmp(what, "fired from their copy") == 0) specials::NoteShot(p.player, s.Gun());
        if (g_logged >= kMaxLogged) continue;
        ++g_logged;
        const double speed = std::sqrt(double(s.Velocity(0)) * s.Velocity(0) + double(s.Velocity(1)) * s.Velocity(1) +
                                       double(s.Velocity(2)) * s.Velocity(2));
        LOG("[shots] player %d fired: gun %u ammo %u %u %u, class %u, from %.1f %.1f %.1f at %.0f m/s, %.1f m from "
            "their copy; %s",
            p.player, s.Gun(), s.Ammo(0), s.Ammo(1), s.Ammo(2), s.BulletClass(), s.Start(0), s.Start(1), s.Start(2),
            speed, gap, what);
    }
    StopSprays(now);
    if (!g_kinds.empty() && now - g_summary_ms > 30000) {
        g_summary_ms = now;
        std::string line;
        for (const auto& [k, n] : g_kinds)
            line += " player " + std::to_string(k >> 16) + " gun " + std::to_string(k & 0xFFFF) + " x" + std::to_string(n) + ";";
        LOG("[shots] received so far:%s; fired here %u", line.c_str(), g_fired);
    }
}

}  // namespace ds2coop::shots
