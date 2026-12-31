#include "mod/abilities.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <vector>

#include "imgui.h"
#include "mod/ability_rules.hpp"
#include "mod/bodies_logic.hpp"
#include "mod/castload.hpp"
#include "mod/config.hpp"
#include "mod/log.hpp"
#include "mod/motion.hpp"
#include "mod/mute.hpp"
#include "mod/nametag.hpp"
#include "mod/pad.hpp"
#include "mod/powerfx.hpp"
#include "mod/session.hpp"
#include "mod/underground.hpp"
#include "mod/weather.hpp"

namespace ds2coop::abilities {
namespace {
using perks::Character;

constexpr Time kJumpDelayMs = 250;

std::atomic<int> g_key{0};  // the menu changes it while the other threads read it
std::atomic<pad::Act> g_pressed{pad::Act::none};
std::atomic<Character> g_ready_who{Character::none};  // for the controller's thread
std::atomic<Time> g_ready_at{0};
std::atomic<bool> g_under{false};
std::array<std::atomic<Time>, net::kMaxPlayers> g_rain_until{};  // the others' Rainys
std::atomic<Time> g_my_rain{0};

std::mutex g_text_lock;
std::string g_text;
std::atomic<bool> g_visible{false};

Point At(const game::WorldTransform& t) { return {t.pos[0], t.pos[1], t.pos[2]}; }

// The ground nearest to `p`, from 2.5 m above to 1.5 m below: the search the game's own teleport uses. Without a hit it gives the point
// back, so it is asked from half a metre up: feet on the ground are not taken for none.
bool Ground(void* entity, const game::WorldTransform& like, Point p, double* z) {
    static bool s_off = false;
    void* fn = game::Get().ground_search;
    if (!fn || s_off) return false;
    game::WorldTransform in = like, out{};
    in.pos[0] = p.x, in.pos[1] = p.y, in.pos[2] = p.z + 0.5;
    __try {
        reinterpret_cast<void*(__fastcall*)(void*, game::WorldTransform*, const game::WorldTransform*)>(fn)(entity, &out, &in);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        s_off = true;
        LOG("[power] the ground search faulted: off in this run");
        return false;
    }
    if (!std::isfinite(out.pos[2]) || std::fabs(out.pos[2] - in.pos[2]) < 0.0015) return false;  // 1 mm is always added
    *z = out.pos[2];
    return true;
}

// Everything of a body that is drawn, out of sight; asked every frame, because the game and the mod show parts again.
struct Unseen {
    std::vector<void*> list;
    void Hide(void* body) {
        if (!body || !game::IsKindOf(body, ".?AVEntity@@")) return;
        std::vector<void*> parts = game::ChildEntities(body);
        parts.push_back(body);
        for (void* p : parts)
            if (!game::EntityHiddenOverride(p) && game::SetEntityHidden(p, true) &&
                std::find(list.begin(), list.end(), p) == list.end()) list.push_back(p);
    }
    void Show() {
        for (void* p : list)
            if (game::IsKindOf(p, ".?AVEntity@@")) game::SetEntityHidden(p, false);
        list.clear();
    }
};

void Tell(void* entity, Step step, const game::WorldTransform& t, int region = 0, int map = 0) {
    if (step != under) fx::Play(-1, step, t.pos);  // the splashes have their own
    fx::Transition(0, entity, step, t.pos, GetTickCount64());
    if (!session::Active()) return;
    net::WorldEvent e;
    e.kind = net::EventKind::power, e.flag = step;
    e.guid[0] = static_cast<std::uint8_t>(region), e.guid[1] = static_cast<std::uint8_t>(map);
    std::copy_n(t.pos, 3, e.pos);
    session::QueueEvent(e);
}

// ---- yours ----
struct Mine {
    Jumps jumps;
    Spell dive, rain;
    // a jump on its way
    Point from{}, target{};
    Time jump_at = 0, check_at = 0;
    Time soft_until = 0;  // a fall does no harm until then
    bool back = false, fell = false;
    // the dive
    enum class Phase { none, sink, walk, rise } phase = Phase::none;
    Time phase_at = 0;
    void* entity = nullptr;
    void* worn = nullptr;
    Unseen unseen;
    double eye = 0, eye_low = 0;  // the camera above the player as she dives, and its lowest while she sinks
    double walked = 0;  // under the ground, and where she was last
    Point last{};
    std::string note;
    Time note_until = 0;
    Character hinted = Character::none;  // whose first use was pointed out last
    Time hint_until = 0;
};
Mine g;

void Note(Time now, const char* text) { g.note = text, g.note_until = now + 3000; }

void PlaceAt(void* entity, game::WorldTransform t, Point p) {
    t.pos[0] = p.x, t.pos[1] = p.y, t.pos[2] = p.z;
    game::PlaceEntity(entity, t);
}

void PressFragile(void* entity, const game::WorldTransform& t, Time now, pad::Act act) {
    const Point me = At(t);
    double z = 0;
    // One key does both, a controller has a button for each.
    Jumps::Press press = g.jumps.Ask(now);
    if (act == pad::Act::back && press != Jumps::Press::back) return Note(now, "No jump to take back");
    if (act == pad::Act::jump) press = now < g.jumps.ready ? Jumps::Press::rest : Jumps::Press::jump;
    switch (press) {
    case Jumps::Press::rest: return Note(now, "She has to rest first");
    case Jumps::Press::back:
        g.target = g.jumps.Home(), g.back = true;
        if (!Ground(entity, t, g.target, &z)) return Note(now, "No way back from here");
        break;
    case Jumps::Press::jump: {
        game::WorldTransform cam{};
        float hfov = 0;
        if (!nametag::Camera(&cam, &hfov) ||
            !FindTarget(At(cam), cam.rot + 3, me, [&](Point p, double* out) { return Ground(entity, t, p, out); }, &g.target)) {
            LOG("[power] Fragile found no ground where she looks");
            return Note(now, "No ground to land on there");
        }
        g.back = false;
    }
    }
    g.from = me, g.jump_at = now + kJumpDelayMs;
    Tell(entity, jump_out, t);
}

void TickFragile(void* entity, const game::WorldTransform& t, Time now) {
    if (g.jump_at && now >= g.jump_at) {
        g.jump_at = 0;
        PlaceAt(entity, t, {g.target.x, g.target.y, g.target.z + kLandAbove});
        g.fell = false;
        g.back ? g.jumps.Back(now) : g.jumps.Jumped(now, g.from);
        g.check_at = now + 1000, g.soft_until = now + kSoftMs;
        game::WorldTransform there = t;
        there.pos[0] = g.target.x, there.pos[1] = g.target.y, there.pos[2] = g.target.z;
        Tell(entity, jump_in, there);
        LOG("[power] Fragile jumped %s (%d more to go back) %.1f m to %.1f %.1f %.1f", g.back ? "back" : "ahead", g.jumps.count, g.from.Distance(g.target), g.target.x, g.target.y,
            g.target.z);
    } else if (g.check_at && now < g.check_at) {
        g.fell |= game::Falling(entity);
    } else if (g.check_at) {
        g.check_at = 0;
        const Point me = At(t);
        if (me.z < g.target.z - 5) {  // through the ground, or off an edge
            PlaceAt(entity, t, g.from);
            g.jumps.Forget();
            Note(now, "No hold there: back again");
            LOG("[power] Fragile fell %.1f m after the jump: put back", g.target.z - me.z);
        } else LOG("[power] Fragile landed, %.1f m from the spot, %s", me.Distance(g.target), g.fell ? "after a fall" : "without a fall");
    }
}

bool Eye(game::WorldTransform* cam) {
    float fov = 0;
    return nametag::Camera(cam, &fov);
}

void EndDive(Time now, const char* how) {
    const game::Steps own = game::TakeSteps();
    if (own.seconds > 0)
        LOG("[power] under the ground: her own steps %.1f m in %.1f s, moved %.1f m; the animation was told %.1f m/s at most", own.metres,
            own.seconds, g.walked, own.told);
    game::SinkFollower(g.entity, 0);
    g.unseen.Show();
    g.phase = Mine::Phase::none;
    g.soft_until = now + kSoftMs;
    g.dive.End(now, kDiveRestMs);
    LOG("[power] Tomorrow's dive %s", how);
}

void Rise(const game::WorldTransform& t, Time now) {
    g.phase = Mine::Phase::rise, g.phase_at = now;
    g.unseen.Show();
    game::SinkFollower(g.entity, SunkUp(0));
    Tell(g.entity, up, t);
}

void PressTomorrow(void* entity, const game::WorldTransform& t, Time now) {
    if (g.phase == Mine::Phase::walk) return Rise(t, now);
    if (g.phase != Mine::Phase::none) return;
    double z = 0;
    if (!g.dive.Can(now)) return Note(now, "She has to rest first");
    if (!Ground(entity, t, At(t), &z)) return Note(now, "Stand on the ground first");
    g.entity = entity, g.worn = castload::WornEntity();
    g.phase = Mine::Phase::sink, g.phase_at = now;
    game::WorldTransform cam{};
    g.eye = g.eye_low = Eye(&cam) ? cam.pos[2] - t.pos[2] : 0;
    Tell(entity, dive, t);
    game::WrapPlayerSounds(entity, g.worn);
    LOG("[power] Tomorrow dives at %.1f %.1f %.1f", t.pos[0], t.pos[1], t.pos[2]);
}

void TickTomorrow(const game::WorldTransform& t, Time now) {
    if (g.phase == Mine::Phase::none) return;
    if (g.phase == Mine::Phase::walk && !g.dive.On(now)) return Rise(t, now);
    const Time ms = now - g.phase_at;
    if (g.phase == Mine::Phase::walk) {
        game::Hurry(g.entity, kUnderRate);
        g.walked += At(t).Distance(g.last), g.last = At(t);
    }
    // The player's own body walks on, unseen with all it carries, so walls and slopes stay the game's. Its gear goes down and up
    // with her (game.cpp PoseToSlotDetour) and is out of sight only while she is under.
    if (g.phase == Mine::Phase::walk) g.unseen.Hide(g.entity);
    if (game::WorldTransform cam{}; g.phase == Mine::Phase::sink && Eye(&cam)) g.eye_low = std::min(g.eye_low, cam.pos[2] - t.pos[2]);
    game::SinkFollower(g.entity, g.phase == Mine::Phase::sink ? SunkDown(ms) : g.phase == Mine::Phase::walk ? kUnderDeep : SunkUp(ms));
    if (g.phase == Mine::Phase::sink && ms >= kSinkMs) {
        g.phase = Mine::Phase::walk, g.phase_at = now;
        LOG("[power] Tomorrow is under; the camera sank %.2f m with her", g.eye - g.eye_low);
        g.walked = 0, g.last = At(t);
        g.dive.Start(now, kUnderMs, kDiveRestMs);
        Tell(g.entity, under, t);
    } else if (g.phase == Mine::Phase::rise && ms >= kRiseMs) EndDive(now, "ended: up again");
}

void PressRainy(void* entity, const game::WorldTransform& t, Time now) {
    if (!g.rain.Can(now)) return Note(now, g.rain.On(now) ? "It is raining already" : "She has to rest first");
    int region = 0, map = 0;
    const bool sky = weather::RainHere(t.pos, kRainMs, &region, &map);
    g.rain.Start(now, kRainMs, kRainRestMs);
    g_my_rain = g.rain.until;
    if (map >= 0 && map < 4) Tell(entity, rain, t, region, map);
    LOG("[power] Rainy mends for %llu s; rain in region %d: %s", kRainMs / 1000, region, sky ? "started" : "could not be started here");
}

void SetText(Character who, bool ready, Time now) {
    std::string s;
    const auto secs = [&](Time until) { return std::to_string((until - now + 999) / 1000) + " s"; };
    if (ready && now < g.note_until) s = g.note;
    else if (ready && who == Character::fragile && g.jumps.back_until > now) s = (pad::Used() ? "R1/RB twice" : KeyName(g_key)) + ": jump back   " + secs(g.jumps.back_until);
    else if (ready && who == Character::fragile && now < g.jumps.ready) s = "Jump ready in " + secs(g.jumps.ready);
    else if (ready && g.phase == Mine::Phase::walk) s = (pad::Used() ? "L3 + R3" : KeyName(g_key)) + ": come up   " + secs(g.dive.until);
    else if (ready && who == Character::tomorrow && g.phase == Mine::Phase::none && now < g.dive.ready) s = "Dive ready in " + secs(g.dive.ready);
    else if (ready && who == Character::rainy && g.rain.On(now)) s = "Mending your cargo   " + secs(g.rain.until);
    else if (ready && who == Character::rainy && now < g.rain.ready) s = "Rain ready in " + secs(g.rain.ready);
    else if (ready && now < g.hint_until) s = "F1 shows how to use her power";
    std::lock_guard<std::mutex> l(g_text_lock);
    g_visible = !s.empty();
    g_text = std::move(s);
}

// ---- the others' ----
struct Copy {
    Unseen unseen;
    void* body = nullptr;
    Time dive_at = 0, up_at = 0;
    Time show_at = 0;  // at the latest, should the "up" be lost
};
Copy g_copies[bodies::kSlots];

void TickCopies(Time now) {
    for (int slot = 1; slot < bodies::kSlots; ++slot) {
        Copy& c = g_copies[slot];
        if (!c.show_at) continue;
        void* body = game::BodyInSlot(slot);
        if (body != c.body || now >= c.show_at) {
            game::SinkFollower(c.body, 0);
            c.unseen.Show();
            game::SilenceSounds(slot, nullptr);
            c = {};
            continue;
        }
        const double sunk = c.up_at ? SunkUp(now - c.up_at) : SunkDown(now - c.dive_at);
        game::SinkFollower(body, sunk);
        sunk == kUnderDeep ? c.unseen.Hide(body) : c.unseen.Show();
        game::SilenceSounds(slot, sunk == kUnderDeep ? body : nullptr);
    }
}
}  // namespace

void Install(const std::string& key) {
    g_key = OverlayKeyCode(key);
    game::InstallSoundWatch();
    game::InstallUnderground();
    const auto& a = game::Get();
    LOG("[power] %s; ground search %s, effects %s", g_key ? (key + " uses the worn character's power").c_str() : "no key (power_key=off)",
        a.ground_search ? "found" : "NOT found: no jump, no dive", a.effect_play_index && a.effect_stop_index ? "found" : "NOT found");
}

void SetKey(int vk) { g_key = vk; }
int Key() { return g_key; }

void OnKey(int vk) {
    pad::KeyPressed();
    if (g_key && vk == g_key) g_pressed = pad::Act::power;
}

void OnPad(pad::Act act) {
    LOG("[pad] %s", act == pad::Act::jump ? "jump" : act == pad::Act::back ? "jump back" : "power");
    g_pressed = act;
}

Character PadPower(Time now, bool* under) {
    *under = g_under;
    return now < g_ready_at + 500 ? g_ready_who.load() : Character::none;
}

void Tick(void* entity, bool ready, const game::WorldTransform& t, Character who, std::uint64_t now) {
    const pad::Act pressed = g_pressed.exchange(pad::Act::none);
    fx::Tick(now);
    TickCopies(now);
    fx::TickVisuals(entity, now, who == Character::fragile);
    if (g.phase != Mine::Phase::none && (!ready || entity != g.entity || castload::WornEntity() != g.worn)) {
        Tell(entity, up, t);
        EndDive(now, "stopped: a scene, a menu, a vehicle or another look");
    }
    if (!ready || who != Character::fragile) g.jump_at = g.check_at = 0;
    if (ready) g.jumps.Look(now, At(t));
    if (ready && pressed != pad::Act::none && !g.jump_at) {
        if (who == Character::fragile) PressFragile(entity, t, now, pressed);
        else if (who == Character::tomorrow) PressTomorrow(entity, t, now);
        else if (who == Character::rainy) PressRainy(entity, t, now);
    }
    if (ready && who == Character::fragile) TickFragile(entity, t, now);
    if (ready) TickTomorrow(t, now);
    g_under = g.phase == Mine::Phase::walk;
    g_ready_who = ready ? who : Character::none, g_ready_at = now;
    if (ready && who != g.hinted && (who == Character::fragile || who == Character::tomorrow || who == Character::rainy))
        g.hinted = who, g.hint_until = now + 8000;
    void* const below = g.phase == Mine::Phase::walk ? g.entity : nullptr;
    game::SilenceSounds(0, below);
    game::Underground(below);
    game::SoftLanding(ready && (g.phase != Mine::Phase::none || now < g.soft_until) ? entity : nullptr);
    SetText(who, ready, now);
}

void Apply(int player, const net::WorldEvent& e, std::uint64_t now) {
    static int s_lines = 0;
    const int me = session::MyPlayer();
    if (player < 0 || player >= net::kMaxPlayers || player == me || e.flag >= kSteps) return;
    if (e.flag != under) fx::Play(player, e.flag, e.pos);
    if (e.flag == rain) {
        g_rain_until[player] = now + kRainMs;
        const bool sky = weather::Rain(player, e.pos, e.guid[1], kRainMs);
        if (s_lines < 100) ++s_lines, LOG("[power] player %d's Rainy mends; rain in region %u: %s", player + 1, e.guid[0], sky ? "started" : "not here");
        return;
    }
    const int slot = me >= 0 ? bodies::SlotOfPlayer(player + 1, me + 1) : 0;
    void* body = slot > 0 && slot < bodies::kSlots ? game::BodyInSlot(slot) : nullptr;
    if (!body) return;
    Copy& c = g_copies[slot];
    fx::Transition(slot, body, e.flag, e.pos, now);
    if (e.flag == dive || e.flag == under) {
        if (!c.show_at || c.up_at) c.dive_at = e.flag == dive ? now : now - kSinkMs;
        c.body = body, c.up_at = 0, c.show_at = now + kUnderMs + 5000;
    } else if (e.flag == up && c.show_at) {
        c.up_at = now, c.show_at = now + kRiseMs;
    }
    if (s_lines < 100) {
        static constexpr const char* kNames[] = {"jumps away", "arrives", "dives", "is under", "comes up"};
        ++s_lines, LOG("[power] player %d's copy %s", player + 1, kNames[e.flag]);
    }
}

bool Mending(int player, std::uint64_t now) {
    return now < (player < 0 ? g_my_rain.load() : player < net::kMaxPlayers ? g_rain_until[player].load() : 0);
}
bool AnyMending(std::uint64_t now) {
    if (Mending(-1, now)) return true;
    for (int p = 0; p < net::kMaxPlayers; ++p)
        if (Mending(p, now)) return true;
    return false;
}

bool Visible() { return g_visible.load(); }

void Draw() {
    std::string text;
    {
        std::lock_guard<std::mutex> l(g_text_lock);
        text = g_text;
    }
    if (text.empty()) return;
    const auto screen = ImGui::GetIO().DisplaySize;
    const auto size = ImGui::CalcTextSize(text.c_str());
    const ImVec2 at((screen.x - size.x) * .5f, screen.y * .12f + 3.2f * ImGui::GetFontSize());  // under the dial (perks.cpp)
    auto* pen = ImGui::GetForegroundDrawList();
    pen->AddRectFilled({at.x - 6, at.y - 3}, {at.x + size.x + 6, at.y + size.y + 3}, IM_COL32(8, 18, 29, 210), 4);
    pen->AddText(at, IM_COL32(139, 230, 247, 255), text.c_str());
}

const char* About(Character who) {
    static std::string s_text;  // menu thread only
    const char* what = who == Character::fragile    ? "jumps up to 30 m to where you look; again within 10 s: back to where you stood, once more: the jump before. Then 5 s of rest."
                       : who == Character::tomorrow ? "goes under the ground for up to 20 s; walk where you want, again: up. Then 5 s of rest."
                       : who == Character::rainy    ? "makes it rain within 80 m of this spot and mends your cases for 10 s. Then 60 s of rest."
                                                    : nullptr;
    if (!what) return "";
    s_text = g_key ? KeyName(g_key) + " " + what : "Her power has no key (power_key=off in ds2coop.ini).";
    return s_text.c_str();
}
}  // namespace ds2coop::abilities
