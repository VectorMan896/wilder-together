#include "mod/solid.hpp"

#include <windows.h>

#include <cstdio>
#include <cstdint>

#include "mod/game.hpp"
#include "mod/log.hpp"

namespace ds2coop::game {

namespace {

template <class T>
T Read(const void* base, std::size_t off) {
    T v{};
    if (base) ReadMemory(static_cast<const char*>(base) + off, &v, sizeof(v));
    return v;
}

// CapsuleComponent: +0x5C in the physics world, +0x60 the character (proxy), +0x7C the inner body's layer.
// Proxy: +0x50 query filter, +0x94 the float its setter keeps, +0xE8 the inner rigid body, +0xF0 the inner filter.
// Filter word: bits 0-6 layer, 7-14 group, 15-22 subsystem, 23-30 don't-collide subsystem, 31 special.
constexpr std::uint32_t kLayerMask = 0x7F;

// Do layers a and b collide: the game's layer-pair test 0x2426420 over the bit table (a triangle of 127 x 127 bits).
bool LayersCollide(const std::uint8_t* table, int a, int b) {
    if (a == 0x7F || b == 0x7F) return false;
    if (a == 0 || b == 0) return true;
    const int lo = a < b ? a : b, hi = a < b ? b : a;
    const int bit = hi - (lo - 1) * lo / 2 + lo * 0x7F;
    std::uint8_t byte = 0;
    return ReadMemory(table + (bit >> 3), &byte, 1) && (byte >> (bit & 7) & 1);
}

using SetFilterFn = void(__fastcall*)(void* proxy, std::uint32_t filter, float value);

bool CallSetFilter(void* fn, void* proxy, std::uint32_t filter, float value) {
    __try {
        reinterpret_cast<SetFilterFn>(fn)(proxy, filter, value);
        return true;
    } __except (EXCEPTION_CONTINUE_SEARCH) {  // inside the engine: let the game crash and dump
        return false;
    }
}

}  // namespace

bool MakeSolid(void* body, void* local) {
    const auto& a = Get();
    const auto* table = a.collision_layer_table ? Read<const std::uint8_t*>(a.collision_layer_table, 0) : nullptr;
    if (!table || !a.capsule_set_filter) {
        LOG("[solid] addresses missing: the body stays walk-through");
        return true;
    }
    char* comp = static_cast<char*>(FindComponent(body, "CapsuleComponent"));
    char* mine = static_cast<char*>(FindComponent(local, "CapsuleComponent"));
    char* proxy = static_cast<char*>(Read<void*>(comp, 0x60));
    char* my_proxy = static_cast<char*>(Read<void*>(mine, 0x60));
    if (!comp || !mine) {
        LOG("[solid] no CapsuleComponent (body %p, you %p): the body stays walk-through", comp, mine);
        return true;
    }
    if (!proxy || !my_proxy || !Read<std::uint8_t>(comp, 0x5C)) return false;  // not in the physics world yet
    WorldTransform at{}, you{};
    if (!GetWorldTransform(body, &at) || !GetWorldTransform(local, &you)) return false;
    const double dx = at.pos[0] - you.pos[0], dy = at.pos[1] - you.pos[1], dz = at.pos[2] - you.pos[2];
    if (dx * dx + dy * dy + dz * dz < 1.0) return false;  // inside you: wait, or the switch would shove you
    // The proxy's setter is the vtable slot +0x260; only the proxy kind's (0x2470A30) is known to be safe here.
    void* setter = Read<void*>(Read<void*>(proxy, 0), 0x260);
    const auto filter = Read<std::uint32_t>(proxy, 0xF0);
    const int layer = static_cast<int>(Read<std::uint32_t>(comp, 0x7C) & kLayerMask);
    const int query = static_cast<int>(Read<std::uint32_t>(my_proxy, 0x50) & kLayerMask);
    char hits[400];
    int len = 0, pick = -1;
    for (int x = 1; x < 0x7F && len < 360; ++x)
        if (LayersCollide(table, query, x)) {
            len += std::snprintf(hits + len, sizeof(hits) - len, " %d", x);
            if (pick < 0 && x != layer && x != query) pick = x;
        }
    hits[len] = 0;
    LOG("[solid] body capsule: kind %u, layer %d, inner filter %08X, inner body %p; your query layer %d (your inner "
        "filter %08X); %d-%d collide: %s; your query hits layers:%s",
        Read<std::uint32_t>(comp, 0x78), layer, filter, Read<void*>(proxy, 0xE8), query, Read<std::uint32_t>(my_proxy, 0xF0),
        query, layer, LayersCollide(table, query, layer) ? "yes" : "no", hits);
    if (setter != a.capsule_set_filter) {
        LOG("[solid] the body's character is not the expected kind (setter %p): left walk-through", setter);
        return true;
    }
    if (LayersCollide(table, query, layer)) {
        LOG("[solid] the layers already collide: the cause is elsewhere, nothing changed");
        return true;
    }
    if (pick < 0) {
        LOG("[solid] no layer your query collides with: left walk-through");
        return true;
    }
    const std::uint32_t now = (filter & ~kLayerMask) | static_cast<std::uint32_t>(pick);
    *reinterpret_cast<volatile std::uint32_t*>(comp + 0x7C) =
        (Read<std::uint32_t>(comp, 0x7C) & ~kLayerMask) | static_cast<std::uint32_t>(pick);  // kept if re-created
    const bool ok = CallSetFilter(setter, proxy, now, Read<float>(proxy, 0x94));
    LOG("[solid] body capsule moved to layer %d (inner filter %08X -> %08X): %s", pick, filter,
        Read<std::uint32_t>(proxy, 0xF0), ok ? "solid" : "FAILED");
    return true;
}

}  // namespace ds2coop::game
