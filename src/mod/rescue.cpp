#include "mod/rescue.hpp"

#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <string>

#include "imgui.h"
#include "mod/edition.hpp"
#include "mod/hooks.hpp"
#include "mod/ingame.hpp"
#include "mod/log.hpp"
#include "mod/rescue-window.hpp"
#include "mod/selfcheck.hpp"
#include "mod/session.hpp"
#include "net/rescue.hpp"

namespace ds2coop::rescue {
namespace {

constexpr Ms kOrderMs = 1500;      // an order older than this counts as "let go": nobody can stay held because our side stopped
constexpr Ms kLongestMs = 35000;   // whatever the orders say
constexpr Ms kSendMs = 200, kHeardMs = 1250;
constexpr Ms kUpMs = 15000, kGoesOnMs = 10000;

// ---- the knock-out state (DSPlayerUnConsciousState, docs/re/rescue-window.md) ----
constexpr std::size_t kLife = 0xC8, kTimer = 0x180, kPlugin = 0x190, kDecided = 0x19C;  // of the state
constexpr std::size_t kTaken = 0x321;  // of the plugin: the game has begun to take them away
constexpr float kDecidesAt = 1.0f, kGetsUp = 60.0f;  // the state ends by itself over 5 s
constexpr std::uint8_t kMules = 1, kArmed = 0x21;  // the answer's kind of camp

void* g_entity = nullptr;            // whose g_life is
std::atomic<void*> g_life{nullptr};  // yours: the others' bodies have such a state too
std::atomic<Order> g_order{Order::letGo};
std::atomic<Ms> g_order_ms{0};
std::atomic<Ms> g_held_ms{0};     // last frame it was held
std::atomic<bool> g_got_up{false};  // the get-up was given to the game

template <class T>
bool Get(void* base, std::size_t off, T* out) {
    return base && game::ReadMemory(static_cast<char*>(base) + off, out, sizeof(T));
}

// 0 health, see below.
constexpr std::size_t kHealth = 0xD8, kLifeBody = 0xA0, kLifeInput = 0xC8;  // of the life component
constexpr std::size_t kFlags = 0x5F4;                                       // of [[life + kLifeInput] + 0x2A8]
constexpr std::uint32_t kDevice = 0x80000;                                  // the device is about to be used
enum class Fatal { none, lying, up, dying };
std::atomic<Fatal> g_fatal{Fatal::none};
std::atomic<Ms> g_fatal_ms{0};   // when that began
std::atomic<Ms> g_catch_ms{0};   // somebody could come, as of then

char* Flags(void* life) {
    void *input = nullptr, *at = nullptr;
    return Get(life, kLifeInput, &input) && Get(input, 0x2A8, &at) && at ? static_cast<char*>(at) + kFlags : nullptr;
}

bool DeviceUsed(void* life) {
    std::uint32_t f = 0;
    const char* at = Flags(life);
    return at && game::ReadMemory(at, &f, 4) && (f & kDevice);
}

using UpdateFn = void(__fastcall*)(void* state, float dt);
UpdateFn g_update = nullptr;
using TakenFn = bool(__fastcall*)(void* plugin, std::uint8_t* kind, int* sub);

// The game's frame of it. Held: the same with no time passed, so everything else in it goes on, also the game's own ways out.
void __fastcall UpdateDetour(void* state, float dt) {
    static void* s_held = nullptr;
    static Ms s_since = 0;
    void *life = nullptr, *plugin = nullptr;
    float timer = 0;
    std::uint8_t decided = 1, taken = 1;
    if (!Get(state, kLife, &life) || !life || life != g_life.load()) return g_update(state, dt);
    g_catch_ms = 0;  // this state has a device's way of its own, which nothing here holds: 0 health while knocked out is a death
    if (g_fatal == Fatal::lying && DeviceUsed(life)) return g_update(state, 0.0f);  // caught just before all the same: Die() ends it
    const bool open = Get(state, kTimer, &timer) && Get(state, kDecided, &decided) && !decided && timer <= kDecidesAt &&
                      Get(state, kPlugin, &plugin) && Get(plugin, kTaken, &taken) && !taken;
    const Ms now = GetTickCount64();
    const bool held = s_held == state && now - g_held_ms < 1000;
    if (!held) s_held = nullptr;
    if (!open || timer + dt <= kDecidesAt) {
        if (held && !open) s_held = nullptr, LOG("[rescue] the game went on by itself after %llu ms", now - s_since);
        return g_update(state, dt);
    }
    const Order order = now - g_order_ms < kOrderMs ? g_order.load() : Order::letGo;
    if (held && order == Order::getUp) {
        const std::uint8_t yes = 1;
        s_held = nullptr;
        if (game::WriteMemory(static_cast<char*>(state) + kDecided, &yes, 1) && game::WriteMemory(static_cast<char*>(state) + kTimer, &kGetsUp, 4)) {
            g_got_up = true;
            LOG("[rescue] held %llu ms, now the game gets you up", now - s_since);
        }
        return g_update(state, dt);
    }
    if (order != Order::letGo && !held) {
        std::uint8_t kind = 0;
        int sub = 0;
        const bool take = reinterpret_cast<TakenFn>(game::Get().knockout_taken)(plugin, &kind, &sub);
        LOG("[rescue] knocked out: the game would %s (kind 0x%X, %d)", take ? "take you away" : "let you get up by yourself", kind, sub);
        if (take && (kind == kMules || kind == kArmed)) s_held = state, s_since = now;
    }
    if (s_held != state) return g_update(state, dt);
    if (order == Order::letGo || now - s_since > kLongestMs) {
        s_held = nullptr;
        LOG("[rescue] let go after %llu ms", now - s_since);
        return g_update(state, dt);
    }
    g_held_ms = now;
    g_update(state, 0.0f);
}

// ---- 0 health (docs/re/rescue-window.md, "0 health") ----
// The game itself has a way back from 0 health: with a charged resuscitation device it does not say PlayerDied, it sets kDevice, lets
// DSPlayerDeathState run to its end and gets the player up; hits do nothing meanwhile. With a partner near, a fatal hit is given that way,
// and the state stands still just before its end. Nobody comes: that way is ended and the health taken again, a death like any other.
constexpr std::size_t kItem = 0x21D4, kCharging = 0x21DC;                   // of the equipment, two places for a device: id, s until charged
constexpr std::size_t kDamage = 0x100, kDeathEnds = 0x1F4;                  // of the state: the damage plugin, when the state is over
constexpr std::size_t kDeviceTime = 0xF84;                                  // of the damage plugin: DSPlayerAedReviveState starts while it is over 0
constexpr Ms kCatchMs = 500, kFirstOrderMs = 300, kNotSeenMs = 5000;

std::uint16_t g_cause = 0;
std::uint64_t g_attacker = ~0ull;

using LifeSetFn = void(__fastcall*)(void* life, float health, int a, int b, std::uint16_t cause, std::uint64_t* attacker);
LifeSetFn g_life_set = nullptr;
using DeathEndsFn = void(__fastcall*)(void* state);
UpdateFn g_death_update = nullptr;
DeathEndsFn g_death_ends = nullptr;

void Now(Fatal f) { g_fatal = f, g_fatal_ms = GetTickCount64(); }

float Health(void* life) {
    float h = -1;
    return Get(life, kHealth, &h) ? h : -1;
}

void __fastcall LifeSetDetour(void* life, float health, int a, int b, std::uint16_t cause, std::uint64_t* attacker) {
    const auto call = [&] { g_life_set(life, health, a, b, cause, attacker); };
    if (life != g_life.load() || health > 0 || g_fatal != Fatal::none || GetTickCount64() - g_catch_ms.load() > kCatchMs || Health(life) <= 0) return call();
    void *body = nullptr, *at = nullptr, *gear = nullptr;
    std::uint32_t item[2] = {};
    float charging[2] = {};
    if (DeviceUsed(life) || !Get(life, kLifeBody, &body) || !Get(body, 0x5718, &at) || !Get(at, 0xB50, &gear) || !gear) return call();
    char* const places = static_cast<char*>(gear) + 0x340;
    if (!game::ReadMemory(places + kItem, item, 8) || !game::ReadMemory(places + kCharging, charging, 8)) return call();
    if ((item[0] && charging[0] <= 0) || (item[1] && charging[1] <= 0)) return call();  // a real one: the game's own business
    // For this one call there is a charged device; the game makes the choice, with its own exceptions (falls, drowning, BTs that pull you under).
    const int n = item[0] ? 1 : 0;
    const std::uint32_t some = 1;
    const float charged = 0;
    if (game::WriteMemory(places + kCharging + 4 * n, &charged, 4)) game::WriteMemory(places + kItem + 4 * n, item[n] ? &item[n] : &some, 4);
    call();
    game::WriteMemory(places + kItem + 4 * n, &item[n], 4);
    game::WriteMemory(places + kCharging + 4 * n, &charging[n], 4);
    if (Health(life) > 0) return;
    const bool ok = DeviceUsed(life);
    LOG("[rescue] 0 health (cause 0x%X): %s", cause, ok ? "a partner can still get you up" : "the game allows no way back here");
    if (!ok) return;
    g_cause = cause, g_attacker = attacker ? *attacker : ~0ull;
    Now(Fatal::lying);
}

void __fastcall DeathUpdateDetour(void* state, float dt) {
    void* life = nullptr;
    float timer = 0, ends = 0;
    if (g_fatal != Fatal::lying || !Get(state, kLife, &life) || !life || life != g_life.load() || !DeviceUsed(life) || !Get(state, kTimer, &timer) ||
        !Get(state, kDeathEnds, &ends))
        return g_death_update(state, dt);
    const Ms now = GetTickCount64(), since = now - g_fatal_ms;
    g_held_ms = now;
    if (timer + dt < ends) return g_death_update(state, dt);  // the fall plays out
    const Order order = now - g_order_ms < kOrderMs ? g_order.load() : Order::letGo;
    if (since > kLongestMs || (order != Order::hold && since > kFirstOrderMs)) {
        const bool up = order == Order::getUp && since <= kLongestMs;
        LOG("[rescue] 0 health for %llu ms, now %s", since, up ? "the game gets you up" : "you die");
        if (up) g_got_up = true;
        Now(up ? Fatal::up : Fatal::dying);
        const float over = ends + 1;
        game::WriteMemory(static_cast<char*>(state) + kTimer, &over, 4);
        return g_death_update(state, dt);
    }
    g_death_update(state, 0.0f);
}

// The end of it, the device's way: DSPlayerAedReviveState comes next. Not when nobody came.
void __fastcall DeathEndsDetour(void* state) {
    void *life = nullptr, *damage = nullptr;
    g_death_ends(state);
    if (g_fatal != Fatal::dying || !Get(state, kLife, &life) || life != g_life.load() || !Get(state, kDamage, &damage) || !damage) return;
    const float none = 0;
    game::WriteMemory(static_cast<char*>(damage) + kDeviceTime, &none, 4);
}

// Nobody came: once the state is left (kDevice off, some health back) the health is taken again. Game thread, every tick, also without a partner.
void Die(Ms now) {
    void* const life = g_life;
    const Ms began = g_fatal_ms, held = g_held_ms;  // either may be set after `now` was read
    const Ms since = now > began ? now - began : 0;
    if (g_fatal == Fatal::lying && since > kNotSeenMs && now > held && now - held > kNotSeenMs) {
        if (!DeviceUsed(life)) return Now(Fatal::none);  // the game went its own way
        LOG("[rescue] 0 health, but the death state never came");
        Now(Fatal::dying);
        if (char* at = Flags(life)) {
            std::uint32_t f = 0;
            if (game::ReadMemory(at, &f, 4)) f &= ~kDevice, game::WriteMemory(at, &f, 4);
        }
        if (Health(life) <= 0) {
            const float one = 1;
            game::WriteMemory(static_cast<char*>(life) + kHealth, &one, 4);
        }
        return;
    }
    if (g_fatal != Fatal::dying) return;
    if (DeviceUsed(life)) {  // the state is not over yet: a body that still tumbles takes its time
        g_fatal_ms = now;
        return;
    }
    if (life && Health(life) > 0) g_life_set(life, 0, 0, 0, g_cause, &g_attacker);
    else if (since < kNotSeenMs) return;
    const bool late = since > kNotSeenMs;
    if (late && Health(life) > 0) LOG("[rescue] nobody came, but the game keeps %.0f health", Health(life));
    if (late || Health(life) <= 0) Now(Fatal::none);
}

// ---- the victim's rules and the checks; game thread ----
struct Mine {
    Trial trial;
    double from[3] = {};
    bool refused = false, was_held = false, end_was = false;
    Ms sent = 0;
    int over_left = 0;  // the end is told this many times more
    net::Rescue out;
    // After it: what the game did.
    Ms up_at = 0, let_go_at = 0;
    double at[3] = {};
    bool fatal = false;  // it was 0 health
};
Mine g_mine;
struct Theirs {
    net::Rescue r;
    Ms heard = 0;
    bool asked = false;
};
std::array<Theirs, 4> g_theirs;

std::mutex g_draw_lock;
std::string g_text;
std::atomic<Ms> g_text_ms{0};

void Say(std::string text, Ms now) {
    std::lock_guard lock(g_draw_lock);
    g_text = std::move(text);
    g_text_ms = g_text.empty() ? 0 : now;
}

bool GiveUpPressed(bool& was) {
    const bool down = (GetAsyncKeyState(VK_F2) & 0x8000) != 0;
    DWORD front = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &front);
    const bool now = down && !was && front == GetCurrentProcessId() && !ingame::Visible() && !selfcheck::Visible();
    was = down;
    return now;
}

double Moved(const double* a, const double* b) { return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]); }

void Judge(const game::GameState& w, const net::Pose& pose, Ms now) {
    if (w.lo & (1ull << 30 | 1ull << 2)) {  // SystemPause, PauseMenu: the game stands still
        if (g_mine.up_at) g_mine.up_at = now;
        if (g_mine.let_go_at) g_mine.let_go_at = now;
        return;
    }
    const bool taken = (w.lo >> 15) & 1, down = (w.lo >> 42) & 1, died = (w.lo >> 41) & 1;
    if (g_mine.up_at && w.known) {
        const double m = Moved(pose.pos, g_mine.at);
        const Ms took = now - g_mine.up_at;
        if (g_mine.fatal) {
            const float health = Health(g_life);
            if (died || took > kUpMs) {
                selfcheck::Auto("rescue-fatal", false, "%s, %llu ms after a partner got you up", died ? "you died all the same" : "you still have no health", took);
                g_mine.up_at = 0;
            } else if (health > 0 && !DeviceUsed(g_life) && !w.loading && took > 2000) {
                selfcheck::Auto("rescue-fatal", m < 20, "%.0f health %llu ms after it, %.1f m from where you lay", health, took, m);
                if (m < 20) selfcheck::Ask("rescue-control", "A partner got you up. Can you see and walk normally, with your cargo still on you?");
                g_mine.up_at = 0;
            }
        } else if (taken || died || took > kUpMs) {
            selfcheck::Auto("rescue-up", false, "%s, %llu ms after a partner got you up", taken ? "the game took you away all the same" : died ? "you died" : "you are still down", took);
            g_mine.up_at = 0;
        } else if (!down && !w.loading) {
            selfcheck::Auto("rescue-up", m < 20, "you are up %llu ms after it, %.1f m from where you lay", took, m);
            if (m < 20) selfcheck::Ask("rescue-control", "A partner got you up. Can you see and walk normally, with your cargo still on you?");
            g_mine.up_at = 0;
        }
    }
    if (g_mine.let_go_at && w.known) {
        const Ms took = now - g_mine.let_go_at;
        if (g_mine.fatal) {
            if (died || took > kGoesOnMs) {
                selfcheck::Auto("rescue-fatal-lets-go", died, "%s, %llu ms after nobody came", died ? "you died" : "you did not die", took);
                g_mine.let_go_at = 0;
            }
        } else if (taken || !down || died || took > kGoesOnMs) {
            selfcheck::Auto("rescue-lets-go", taken || !down || died, "%s, %llu ms after nobody came", taken ? "the game took you away" : died ? "you died" : !down ? "you got up" : "you still lie there", took);
            g_mine.let_go_at = 0;
        }
    }
}

void Victim(void* entity, const game::GameState& w, const net::Pose& pose, Ms now, const std::array<net::Party, 4>& peers, unsigned fresh,
            const double* metres, int me) {
    if (entity != g_entity || !g_life) {
        g_entity = entity;
        g_life = entity ? game::FindComponent(entity, "DSPlayerLifeComponent") : nullptr;
        g_fatal = Fatal::none;
    }
    Die(now);
    Judge(w, pose, now);
    const bool zero = g_fatal == Fatal::lying;
    const bool faint = zero || (w.known && (w.lo & (1ull << 42)));
    if (faint && g_mine.trial.phase == Phase::clear) {
        std::memcpy(g_mine.from, pose.pos, sizeof(g_mine.from));
        g_mine.refused = g_mine.fatal = false;
        if (!g_life) LOG("[rescue] off this time: your life component was not found");
    }
    if (zero) g_mine.fatal = true;
    const bool blocked = !w.known || !entity || w.loading || w.cutscene || pose.flags != net::Pose::kHasEntity || Moved(pose.pos, g_mine.from) > 5 ||
                         (w.lo & (1ull << 14 | 1ull << 15 | 1ull << 41)) || (w.hi & 1);
    std::array<Peer, 4> near_by{};
    for (int i = 0; i < 4; ++i) {
        const auto& p = peers[i];
        near_by[i] = {i != me && (fresh & (1u << i)) && !p.cinematic && !p.down && p.hp > 0 && p.hp <= 100, metres[i]};
    }
    // A fatal hit is only caught while somebody could come.
    const bool can = w.known && entity && !w.loading && !w.cutscene && pose.flags == net::Pose::kHasEntity && !(w.lo & (1ull << 14 | 1ull << 15 | 1ull << 41)) && !(w.hi & 1);
    for (const auto& p : near_by)
        if (can && !faint && p.eligible && p.metres >= 0 && p.metres <= kReachMetres) g_catch_ms = now;
    if (g_fatal == Fatal::up && !g_mine.up_at && now - g_fatal_ms > 1000) g_fatal = Fatal::none;  // judged
    const Trial old = g_mine.trial;
    g_mine.trial.Update(now, faint || (!w.known && old.phase != Phase::clear), blocked, near_by);
    const Trial& t = g_mine.trial;
    if (t.phase != old.phase || t.helper != old.helper)
        LOG("[rescue] +%llu ms %s, helper %d", t.start && now >= t.start ? now - t.start : 0, Name(t.phase), t.helper + 1);
    const bool held = now - g_held_ms < 500;
    const bool end = GiveUpPressed(g_mine.end_was);
    if (held && end && !g_mine.refused) g_mine.refused = true, LOG("[rescue] you do not wait");
    g_order = OrderFor(t, near_by, g_mine.refused);
    g_order_ms = now;

    const bool up = g_got_up.exchange(false);
    if (up) g_mine.up_at = now, std::memcpy(g_mine.at, pose.pos, sizeof(g_mine.at));
    if (up || (g_mine.was_held && !held)) {
        if (!up && g_mine.was_held) g_mine.let_go_at = now;
        g_mine.out = {up ? net::RescuePhase::up : net::RescuePhase::over, up && old.helper >= 0 ? static_cast<std::uint8_t>(old.helper) : net::kNoHelper, 0, 0, 0};
        if (up && old.helper < 0) g_mine.out.phase = net::RescuePhase::over;
        g_mine.over_left = 5, g_mine.sent = 0;
        Say({}, now);
    }
    g_mine.was_held = held && !up;
    if (g_mine.was_held) g_mine.let_go_at = 0;  // held again after a pause
    if (g_mine.was_held) {
        const bool helping = t.helper >= 0;
        const Ms gone = now - t.start, with = helping ? now - t.since : 0;
        g_mine.out = {helping ? net::RescuePhase::helping : net::RescuePhase::waiting, helping ? static_cast<std::uint8_t>(t.helper) : net::kNoHelper,
                      static_cast<std::uint8_t>(gone < kWindowMs ? (kWindowMs - gone) / 1000 : 0), static_cast<std::uint8_t>(with < kHelpMs ? with * 100 / kHelpMs : 100), 0};
        char b[160];
        if (helping) std::snprintf(b, sizeof(b), "%s is getting you up: %u%%", session::DisplayName(t.helper).c_str(), g_mine.out.percent);
        else std::snprintf(b, sizeof(b), "A partner can still get you up: %u s\nEnd: do not wait", g_mine.out.left_s);
        Say(b, now);
    }
    if ((g_mine.was_held || g_mine.over_left > 0) && now - g_mine.sent >= kSendMs) {
        g_mine.sent = now;
        if (!g_mine.was_held) --g_mine.over_left;
        session::PublishRescue(g_mine.out);
    }
}

void Helper(Ms now, const double* metres, int me) {
    std::string text;
    for (int i = 0; i < 4; ++i) {
        Theirs& t = g_theirs[i];
        if (i == me || !session::PlayerConnected(i)) {
            t = {};
            continue;
        }
        net::Rescue r;
        if (session::TakeRescue(i, &r)) {
            if (r.phase != t.r.phase) LOG("[rescue] player %d: %s, helper %d", i + 1, r.phase == net::RescuePhase::over ? "over" : r.phase == net::RescuePhase::waiting ? "down, waits" : r.phase == net::RescuePhase::helping ? "is being helped" : "got up", r.helper == net::kNoHelper ? 0 : r.helper + 1);
            if (r.phase == net::RescuePhase::up && t.r.phase != r.phase && r.helper == me)
                selfcheck::Ask("rescue-seen", "You got %s up. Did they stand up on your screen, where they lay?", session::DisplayName(i).c_str());
            t.r = r, t.heard = now;
        }
        if (!t.heard || now - t.heard > kHeardMs) {
            t = {};
            continue;
        }
        if (!text.empty()) continue;
        const std::string name = session::DisplayName(i);
        char b[200] = "";
        if (t.r.phase == net::RescuePhase::waiting && metres[i] >= 0 && metres[i] <= kReachMetres)
            std::snprintf(b, sizeof(b), "%s is down, %.0f m away. Stand beside them to get them up: %u s", name.c_str(), metres[i], t.r.left_s);
        else if (t.r.phase == net::RescuePhase::helping && t.r.helper == me)
            std::snprintf(b, sizeof(b), "Stay close: getting %s up, %u%%", name.c_str(), t.r.percent);
        text = b;
    }
    if (!g_mine.was_held) Say(std::move(text), now);
}

}  // namespace

void Install() {
    if constexpr (kDevTools) {
        const auto& a = game::Get();
        if (!a.knockout_update || !a.knockout_taken || !hooks::Create("knockout_update", reinterpret_cast<UpdateFn>(a.knockout_update), &UpdateDetour, &g_update))
            LOG("[rescue] off: a knocked-out player cannot be helped");
        // life_set last: without the other two a fatal hit stays one.
        else if (!a.life_set || !a.death_update || !a.death_ends ||
                 !hooks::Create("death_update", reinterpret_cast<UpdateFn>(a.death_update), &DeathUpdateDetour, &g_death_update) ||
                 !hooks::Create("death_ends", reinterpret_cast<DeathEndsFn>(a.death_ends), &DeathEndsDetour, &g_death_ends) ||
                 !hooks::Create("life_set", reinterpret_cast<LifeSetFn>(a.life_set), &LifeSetDetour, &g_life_set))
            LOG("[rescue] off for 0 health: that is a death as always");
    }
}

void Tick(void* entity, const game::GameState& w, const net::Pose& pose, unsigned long long now, const std::array<net::Party, 4>& peers,
          unsigned fresh, const double* metres, int me) {
    if constexpr (kDevTools) {
        if (!g_update) return;
        Victim(entity, w, pose, now, peers, fresh, metres, me);
        Helper(now, metres, me);
    }
}

void Reset() {
    g_order = Order::letGo;
    Die(GetTickCount64());
    g_mine = {}, g_theirs = {};
    Say({}, 0);
}

bool Visible() {
    const Ms at = g_text_ms.load();
    return at && GetTickCount64() - at < 1000;
}

void Draw() {
    if (!Visible()) return;
    std::string text;
    {
        std::lock_guard lock(g_draw_lock);
        text = g_text;
    }
    if (text.empty()) return;
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos({size.x * 0.5f, size.y * 0.75f}, ImGuiCond_Always, {0.5f, 0.5f});
    ImGui::SetNextWindowBgAlpha(0.8f);
    if (ImGui::Begin("##rescue", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                                              ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings))
        ImGui::TextUnformatted(text.c_str());
    ImGui::End();
}

}  // namespace ds2coop::rescue
