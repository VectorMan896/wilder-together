// Includes code from Stranded Together 2 by TrollTaylor, https://github.com/TrollTaylor/stranded-together-2
// Copyright (C) 2026 TrollTaylor and contributors, GPL-3.0: after Stranded Together 2 v0.4.0, native/mod/features/players_suit.cpp (PutBack) and
// docs/re/suit.md, see THIRD-PARTY-NOTICES.txt. Changed for this mod: all of your look from before the load, not only what was chosen in the page.
#include "mod/ownlook.hpp"

#include <windows.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <optional>

#include "mod/game.hpp"
#include "mod/log.hpp"

namespace ds2coop::ownlook {
namespace {

// The page's block: +0 mask, +1 cap, +2 glasses, +0x26 pattern, +0x28 colour, +0x2C three colours; from +0x39 the open page's own.
constexpr std::size_t kSet = 0x39, kPattern = 0x26, kInUse = 0x3A;
using Page = std::array<std::uint8_t, kSet>;
std::optional<Page> g_page;
bool g_done = false;
unsigned long long g_calm = 0;

template <class T>
T Rd(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}
char* Block() {
    void* at = game::Get().look_block_pattern;
    return at && game::Get().look_to_block && game::Get().look_from_block ? static_cast<char*>(at) - kPattern : nullptr;
}
char* State(void* player) { return Rd<char*>(player, 0x56D0); }

// `on` null: what you have on, into the block and out of it. Else: that, onto you.
bool Call(char* state, char* block, Page* out, const Page* on) {
    using Fn = void(__fastcall*)(char*);
    __try {
        reinterpret_cast<Fn>(game::Get().look_to_block)(state);
        if (out) std::memcpy(out->data(), block, kSet);
        if (on) {
            std::memcpy(block, on->data(), kSet);
            reinterpret_cast<Fn>(game::Get().look_from_block)(state);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}  // namespace

void Remember(void* player) {
    g_done = false, g_calm = 0;
    if (!player) return;
    char *state = State(player), *block = Block();
    Page p{};
    if (!state || !block || Rd<std::uint8_t>(block, kInUse) || !Call(state, block, &p, nullptr)) return LOG("[look] what you have on could not be read: you keep the look of the save");
    g_page = p;
    LOG("[look] yours remembered: pattern %u, cap %u, glasses %u, mask %u", p[kPattern], p[1], p[2], p[0]);
}

void Tick(void* player, bool here, unsigned long long now) {
    if (!here || g_done || !g_page) return;
    char *state = State(player), *block = Block();
    // Until the game itself has put on what the save says (the wanted values are in force), the block would be filled with something else.
    const bool still = state && block && !Rd<std::uint8_t>(block, kInUse) && Rd<std::uint8_t>(state, 0x16CAC) == Rd<std::uint8_t>(state, 0x16CAD) &&
                       Rd<std::uint32_t>(state, 0x16CB0) == Rd<std::uint32_t>(state, 0x16CB4) && Rd<std::uint8_t>(state, 0x16CC4) == Rd<std::uint8_t>(state, 0x16CC5);
    if (!still || !g_calm) return void(g_calm = still ? now : 0);
    if (now - g_calm < 500) return;
    g_done = true;
    const bool ok = Call(state, block, nullptr, &*g_page);
    LOG("[look] your own look is put on again in the host's world%s", ok ? "" : ": the game call FAULTED");
}

}  // namespace ds2coop::ownlook
