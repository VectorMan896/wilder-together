#include "mod/pad.hpp"

#include <windows.h>

#include <array>
#include <atomic>
#include <bitset>

#include "mod/abilities.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/ingame.hpp"
#include "mod/log.hpp"
#include "mod/pad_rules.hpp"

namespace ds2coop::pad {
namespace {
constexpr int kPads = 4, kValues = 0x1B0;  // the list ends where the touch points begin (state +0x1D0)

using ReadFn = std::uint64_t(__fastcall*)(void* self, int pad, std::uint8_t* state);
ReadFn g_read = nullptr;
std::atomic<bool> g_used{false};
SRWLOCK g_lock = SRWLOCK_INIT;  // the game has two callers

// Each place of the list once, when it first has a value: with Steam Input the game gets actions, whose places are not known.
void Note(const std::uint8_t* v) {
    static std::bitset<kValues> s_seen;
    static int s_lines = 0;
    for (int i = 0; i < kValues; ++i) {
        if (v[i] < 128 || s_seen[i]) continue;
        s_seen[i] = true;
        if (++s_lines <= 60) LOG("[pad] button %d pressed for the first time (%s)", i, i < kButtons ? kNames[i] : "not a plain button");
    }
}

std::uint64_t __fastcall ReadDetour(void* self, int pad, std::uint8_t* state) {
    const std::uint64_t r = g_read(self, pad, state);
    if (!state || pad < 0 || pad >= kPads) return r;
    static std::array<Presses, kPads> s_presses;
    std::uint8_t* const v = state + 0x20;
    AcquireSRWLockExclusive(&g_lock);
    Note(v);
    for (int b = 0; b < kButtons; ++b)
        if (v[b] >= 128) g_used = true;
    bool under = false;
    const Character who = ingame::Visible() ? Character::none : abilities::PadPower(GetTickCount64(), &under);
    const Act act = s_presses[pad].Feed(v, GetTickCount64(), who, under);
    ReleaseSRWLockExclusive(&g_lock);
    if (act != Act::none) abilities::OnPad(act);
    return r;
}
}  // namespace

void Install() {
    void* const f = game::Get().pad_read;
    if (!f || !hooks::Create("pad_read", reinterpret_cast<ReadFn>(f), &ReadDetour, &g_read)) g_read = nullptr;
    LOG("[pad] the powers on a controller: %s", Ready() ? "on" : "NOT possible (an address is missing)");
}

bool Ready() { return g_read != nullptr; }
bool Used() { return g_used.load(std::memory_order_relaxed); }
void KeyPressed() { g_used = false; }
}  // namespace ds2coop::pad
