#include "mod/gunbox.hpp"

#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdint>

#include "mod/bodies_logic.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"

namespace ds2coop::gunbox {
namespace {

// The player's draw-a-gun state holds the case: +0x98 the player, +0x1BC 1 built, 2 shown, +0x1C0 2 the pieces thrown,
// +0x1E0 the case, +0x200 its handle, +0x220 count and +0x228 list of the pieces (object references of 0x20 bytes, each
// pointing at entity +0x20).
constexpr std::size_t kPlayer = 0x98, kShown = 0x1BC, kThrown = 0x1C0, kCase = 0x1E0, kHandle = 0x200, kCount = 0x220, kList = 0x228;
constexpr unsigned long long kLongestMs = 8000;
enum Step : std::uint8_t { built, shown, thrown, over };
constexpr const char* kStepName[] = {"built", "shown", "broken open", "cleared away"};

template <class T>
T Rd(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}

using BuildFn = void(__fastcall*)(void* state, std::uint8_t size);
BuildFn g_build = nullptr;
std::atomic<void*> g_yours{nullptr};
std::atomic<int> g_size{-1};  // set by the hook, taken by Tick
int g_lines = 0;

void __fastcall BuildDetour(void* state, std::uint8_t size) {
    g_build(state, size);
    if (game::InPartnerScope() || Rd<void*>(state, kPlayer) != game::LocalPlayerEntity()) return;
    g_yours.store(state);
    g_size.store(size);
}

void Send(Step step, int size) {
    net::WorldEvent e;
    e.kind = net::EventKind::gun_case, e.flag = step, e.guid[0] = static_cast<std::uint8_t>(size);
    session::QueueEvent(e);
}

// A copy's case: a state of our own with only what the game's builder uses. Kept for the whole run: the game's object
// references in it are linked by address, and it empties them itself when the entities go with their world.
struct Copy {
    alignas(16) std::uint8_t state[0x240] = {};
    unsigned long long since = 0;  // 0: none
};
Copy g_copies[bodies::kSlots];

bool CallBuild(void* state, std::uint8_t size) {
    __try {
        g_build(state, size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Runs `act` on each piece, then on the handle. Returns how many.
template <class Act>
int Pieces(void* state, Act act) {
    int n = 0;
    const int count = Rd<int>(state, kCount);
    char* list = Rd<char*>(state, kList);
    for (int i = 0; list && i < count && i < 16; ++i)
        if (char* e = Rd<char*>(list, 0x20 * std::size_t(i))) act(e - 0x20, false), ++n;
    if (char* e = Rd<char*>(state, kHandle)) act(e - 0x20, true), ++n;
    return n;
}

bool Throw(void* entity, bool handle, const game::WorldTransform& from) {
    using Detach = void(__fastcall*)(void*);
    using Push = void(__fastcall*)(void*, const float*, const void*);
    alignas(16) float v[4] = {};
    game::WorldTransform at{};
    if (game::GetWorldTransform(entity, &at)) {
        double d[3], len = 0;
        for (int i = 0; i < 3; ++i) d[i] = at.pos[i] - from.pos[i], len += d[i] * d[i];
        len = std::sqrt(len);
        for (int i = 0; len > 1e-4 && i < 3; ++i) v[i] = static_cast<float>(d[i] / len * 2.0);  // 2 m/s outward, the game's own
    }
    __try {
        reinterpret_cast<Detach>(game::Get().part_let_go)(entity);
        if (!handle) reinterpret_cast<Push>(game::Get().part_push)(entity, v, static_cast<char*>(entity) + 0xE8);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool Release(void* ref) {
    __try {
        reinterpret_cast<void(__fastcall*)(void*)>(game::Get().ref_release)(ref);
        *static_cast<void**>(ref) = nullptr;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// As the game ends it (0x112DDA0): a piece already thrown fades by itself, the rest is removed.
void Clear(Copy& c) {
    if (!c.since) return;
    c.since = 0;
    const game::PartnerScope scope;
    Pieces(c.state, [](char* e, bool) {
        const std::uint8_t fade = 1;
        if (Rd<int>(e, 0x3A0) == 3) game::WriteMemory(e + 0x3A4, &fade, 1);
        else game::RemoveEntity(e, false);
    });
    if (char* e = Rd<char*>(c.state, kCase)) game::RemoveEntity(e - 0x20, false);
    char* list = Rd<char*>(c.state, kList);
    for (int i = 0, n = Rd<int>(c.state, kCount); list && i < n && i < 16; ++i) Release(list + 0x20 * std::size_t(i));
    Release(c.state + kHandle);
    Release(c.state + kCase);
    *reinterpret_cast<int*>(c.state + kCount) = 0;
}

}  // namespace

void Install() {
    const auto& a = game::Get();
    const bool all = a.gun_case_build && a.entity_set_visible && a.part_let_go && a.part_push && a.ref_release;
    const bool ok = all && hooks::Create("gun_case_build", reinterpret_cast<BuildFn>(a.gun_case_build), &BuildDetour, &g_build);
    LOG("[case] gun cases %s", ok ? "break on the copies too" : "do not show on the copies (a game function was not found)");
}

void Tick(unsigned long long now) {
    static void* s_state = nullptr;
    static int s_size = 0;
    static Step s_step = over;
    static unsigned long long s_since = 0;
    const auto next = [&](Step step) {
        s_step = step;
        Send(step, s_size);
        if (g_lines < 80) ++g_lines, LOG("[case] your gun's case (size %d) %s, %.2f s", s_size, kStepName[step], (now - s_since) / 1000.0);
    };
    if (const int size = g_size.exchange(-1); size >= 0) {
        if (s_step != over) next(over);
        s_state = g_yours.load(), s_size = size, s_since = now;
        next(built);
    }
    if (s_step == built && Rd<int>(s_state, kShown) == 2) next(shown);
    if (s_step == shown && Rd<int>(s_state, kThrown) == 2) next(thrown);
    if (s_step != over && (!Rd<void*>(s_state, kCase) || now - s_since > kLongestMs)) next(over);
    for (int slot = 1; slot < bodies::kSlots; ++slot) {
        Copy& c = g_copies[slot];
        if (c.since && (now - c.since > kLongestMs || game::BodyInSlot(slot) != Rd<void*>(c.state, kPlayer))) Clear(c);
    }
}

void Apply(int player, const net::WorldEvent& e, unsigned long long now) {
    static bool s_off = false;
    const int me = session::MyPlayer();
    const int slot = me >= 0 ? bodies::SlotOfPlayer(player + 1, me + 1) : 0;
    void* body = slot > 0 && slot < bodies::kSlots ? game::BodyInSlot(slot) : nullptr;
    if (s_off || !g_build || !body || e.flag > over || e.guid[0] > 3) return;
    Copy& c = g_copies[slot];
    const game::PartnerScope scope;  // what it makes is the copy's
    int n = 0;
    bool ok = true;
    if (e.flag == built) {
        Clear(c);
        const game::GameState gs = game::ReadGameState();
        if (gs.cutscene || gs.loading) return;
        *reinterpret_cast<void**>(c.state + kPlayer) = body;
        c.since = now;
        ok = CallBuild(c.state, e.guid[0]);
        n = Pieces(c.state, [](char*, bool) {});
    } else if (!c.since) {
        return;
    } else if (e.flag == shown) {
        n = Pieces(c.state, [&](char* p, bool) { ok &= game::SetEntityVisible(p, true); });
    } else if (e.flag == thrown) {
        game::WorldTransform from{};
        if (char* box = Rd<char*>(c.state, kCase)) game::GetWorldTransform(box - 0x20, &from);
        n = Pieces(c.state, [&](char* p, bool handle) { ok &= Throw(p, handle, from); });
    } else {
        n = Pieces(c.state, [](char*, bool) {});
        Clear(c);
    }
    if (!ok) s_off = true;
    if (!ok || g_lines < 80)
        ++g_lines, LOG("[case] player %d's gun case (size %d) on their copy: %s, %d part(s)%s", player + 1, e.guid[0],
                       kStepName[e.flag], n, ok ? "" : "; FAULT: off until the game is started again");
}

}  // namespace ds2coop::gunbox
