// Includes code from Stranded Together 2 by TrollTaylor, https://github.com/TrollTaylor/stranded-together-2
// Copyright (C) 2026 TrollTaylor and contributors, GPL-3.0. Used here, changed for this mod: putting a small piece of machine code in place as a hook (HookLookup in map.cpp). Details: THIRD-PARTY-NOTICES.txt.
#include "mod/underground.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>

#include "mod/ability_rules.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"

// The places where the game asks for a stabilizer were found with the help of "Sam's Dooms - Teleportation and Tar transport" 1.0.7 by
// Osiyossmusic (Osi & Yoss Music), used with the author's permission: https://www.nexusmods.com/deathstranding2onthebeach/mods/123
// See THIRD-PARTY-NOTICES.txt.

namespace ds2coop::game {
namespace {
// Read by the AI's and the player's job threads.
std::atomic<const void*> g_player{nullptr}, g_load{nullptr};
std::atomic<std::uint64_t> g_id{0};
std::atomic<unsigned> g_unseen{0}, g_unheard{0}, g_unfelt{0}, g_weightless{0}, g_steady{0};

// Game thread: what is put back.
char* g_worn = nullptr;     // the equipment whose stabilizer count is ours
char* g_battery = nullptr;  // where the battery's charge is kept
float g_charge = 0, g_held = 0;

// The equipment's summary: how many of each backpack part are worn, by type (0x52C0 + 4 * type).
constexpr std::size_t kSummary = 0x340, kStabilizer3 = 0x52EC, kPartsOff = 0x56F4;
constexpr std::size_t kCharge = 0x16C60, kChargeEmpty = 0x16C30;

template <class T>
T Read(const void* at, std::size_t offset) {
    T v{};
    if (at) ReadMemory(static_cast<const char*>(at) + offset, &v, sizeof(v));
    return v;
}
bool Hers(const void* stimulus) {
    const std::uint64_t id = g_id.load(std::memory_order_relaxed);
    return id && stimulus && Read<std::uint64_t>(stimulus, 0x98) == id;
}

// AIVisualSensor: can this sensor see this stimulus?
using EyeFn = bool(__fastcall*)(void*, void*, void*, void*, void*, void*, float, void*, void*);
EyeFn g_eye = nullptr;
bool __fastcall EyeDetour(void* sensor, void* a, void* b, void* stimulus, void* c, void* out, float d, void* e, void* f) {
    const bool seen = g_eye(sensor, a, b, stimulus, c, out, d, e, f);
    if (!seen || !Hers(stimulus)) return seen;
    ++g_unseen;
    return false;
}

// DSAIAuralSensor: how loud this stimulus is for it, in and out.
using EarFn = void(__fastcall*)(void*, float*, void*, void*, void*);
EarFn g_ear = nullptr;
void __fastcall EarDetour(void* sensor, float* level, void* ai, void* stimulus, void* owner) {
    g_ear(sensor, level, ai, stimulus, owner);
    if (Hers(stimulus)) *level = -1000, ++g_unheard;
}

// DSAIProximitySensor: is the player (it knows no one else) close?
using CloseFn = void(__fastcall*)(void*, void*, void*, float, void*, void*);
CloseFn g_close = nullptr;
void __fastcall CloseDetour(void* sensor, void* a, void* b, float c, void* ai, void* out) {
    if (g_player.load(std::memory_order_relaxed)) ++g_unfelt;
    else g_close(sensor, a, b, c, ai, out);
}

// The weight of all that hangs on a carrier.
using WeightFn = float(__fastcall*)(void*);
WeightFn g_weight = nullptr;
float __fastcall WeightDetour(void* carrier) {
    if (!carrier || carrier != g_load.load(std::memory_order_relaxed)) return g_weight(carrier);
    ++g_weightless;
    return 0;
}

// Whether the player keeps their feet at this lean; false once it has made them stumble.
using StumbleFn = bool(__fastcall*)(void*);
StumbleFn g_stumble = nullptr;
bool __fastcall StumbleDetour(void* state) {
    const void* player = g_player.load(std::memory_order_relaxed);
    if (!player || Read<const void*>(state, 0x30) != player) return g_stumble(state);
    ++g_steady;
    return true;
}

// A fall is caught as by a stabilizer (FallGate).
void* g_spared = nullptr;
void* g_fall = nullptr;
bool HookFall(void* target) {
    const auto code = abilities::FallGate(&g_spared, &g_fall);
    void* at = target ? VirtualAlloc(nullptr, code.size(), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE) : nullptr;
    if (!at) return false;
    std::memcpy(at, code.data(), code.size());
    DWORD before;
    return VirtualProtect(at, code.size(), PAGE_EXECUTE_READ, &before) && FlushInstructionCache(GetCurrentProcess(), at, code.size()) &&
           hooks::CreateRaw("fall_guard", target, at, &g_fall);
}

// A stabilizer of the best kind, with power: the game then keeps her upright, on her feet and her cargo straight by itself. The charge
// is held, so the dive costs none.
void Steady(char* player) {
    char* worn = Read<char*>(Read<char*>(player, 0x5718), 0xB50);
    if (worn && !Read<std::uint8_t>(worn, kSummary + kPartsOff) && !Read<int>(worn, kSummary + kStabilizer3)) {
        const int one = 1;
        if (WriteMemory(worn + kSummary + kStabilizer3, &one, sizeof(one))) g_worn = worn;
    }
    char* battery = Read<char*>(player, 0x56D0);
    if (!battery) return;
    const float now = Read<float>(battery, kCharge);
    if (battery != g_battery) {
        g_battery = battery, g_charge = now;
        g_held = std::max(now, Read<float>(battery, kChargeEmpty) + 1);
    }
    if (now > g_held) g_charge = g_held = now;  // it is being charged
    else if (now < g_held) WriteMemory(battery + kCharge, &g_held, sizeof(g_held));
}

void PutBack(char* player) {
    if (g_worn && player && Read<char*>(Read<char*>(player, 0x5718), 0xB50) == g_worn && Read<int>(g_worn, kSummary + kStabilizer3) == 1) {
        const int none = 0;
        WriteMemory(g_worn + kSummary + kStabilizer3, &none, sizeof(none));
    }
    if (g_battery && player && Read<char*>(player, 0x56D0) == g_battery) WriteMemory(g_battery + kCharge, &g_charge, sizeof(g_charge));
    g_worn = g_battery = nullptr;
}
}  // namespace

void InstallUnderground() {
    const auto& a = Get();
    const auto hook = [](const char* name, void* at, auto* detour, auto** original, const char* without) {
        if (!at || !hooks::Create(name, at, detour, original)) LOG("[under] %s: %s", name, without);
    };
    hook("eye_test", a.eye_test, &EyeDetour, &g_eye, "enemies see her under the ground");
    hook("hear_level", a.hear_level, &EarDetour, &g_ear, "enemies hear her under the ground");
    hook("close_test", a.close_test, &CloseDetour, &g_close, "enemies notice her when close, under the ground");
    hook("weight_sum", a.weight_sum, &WeightDetour, &g_weight, "her cargo weighs under the ground");
    hook("stumble", a.stumble, &StumbleDetour, &g_stumble, "she can stumble under the ground");
    if (!HookFall(a.fall_guard)) LOG("[under] fall_guard: a fall after a jump or dive does harm");
}

void SoftLanding(void* player) { g_spared = player; }

void Underground(void* player) {
    static void* s_player = nullptr;
    if (player) {
        g_id = Read<std::uint64_t>(player, 0x320);
        g_load = Read<const void*>(Read<char*>(player, 0x56D8), 0x50);
        g_player = player;
        Steady(static_cast<char*>(player));
    }
    if (player == s_player) return;
    if (!player) {
        g_player = nullptr, g_load = nullptr, g_id = 0;
        LOG("[under] kept from her: seen %u, heard %u, close %u, weight %u, stumble checks %u; stabilizer %s, charge %.0f (%.0f held)",
            g_unseen.exchange(0), g_unheard.exchange(0), g_unfelt.exchange(0), g_weightless.exchange(0), g_steady.exchange(0),
            g_worn ? "lent" : "her own", g_charge, g_held);
        // Not after a load: the player is another then, and the old one's memory not ours.
        PutBack(IsKindOf(s_player, ".?AVDSPlayerEntity@@") ? static_cast<char*>(s_player) : nullptr);
    }
    s_player = player;
}

}  // namespace ds2coop::game
