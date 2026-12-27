#include <windows.h>
#include <array>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include "mod/combatprobe.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/weapons.hpp"

using namespace ds2coop;
namespace {
game::Addresses addresses;
std::map<std::string, void*> callbacks;
std::string lines;
unsigned calls = 0;
using Buffer = std::array<unsigned char, 0x1000>;
Buffer entity{}, block{}, component{}, request{}, info{}, definition{};
template<class T> void Put(Buffer& b, unsigned off, T v) { std::memcpy(b.data() + off, &v, sizeof(v)); }
void* Spawn(void*) { ++calls; return entity.data(); }
void* Enter(void*, void*, void*, void* arg) { ++calls; return arg; }
void Apply(void*, void*) { ++calls; Put(block, 0x5c, 95.f); }
void React(void*, void*, std::uintptr_t) { ++calls; }
void Update(void*, float dt) { ++calls; Put(component, 0xf8, 0.5f - dt); }
bool Has(const char* s) { return lines.find(s) != std::string::npos; }
}

namespace ds2coop::game {
const Addresses& Get() { return addresses; }
bool ReadMemory(const void* at, void* out, std::size_t size) {
    std::memcpy(out, at, size);
    return true;
}
std::uint16_t HeldWeaponId(void*) { return 80; }
}
namespace ds2coop::hooks {
bool CreateRaw(const char* name, void* target, void* detour, void** original) {
    if (!target) return false;
    callbacks[name] = detour;
    *original = target;
    return true;
}
}
namespace ds2coop::throws {  // the probe's throw detour hands the making to throws.cpp
void* OnCreate(void* params, void* (*original)(void*)) { return original(params); }
}
namespace ds2coop::log {
void Write(const char* fmt, ...) {
    char buf[1024]{};
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    lines += buf;
    lines += '\n';
}
}

#define EXPECT(x) do { if (!(x)) { std::printf("failed line %d: %s\n%s", __LINE__, #x, lines.c_str()); return 1; } } while (0)
int main() {
    addresses.probe_throw_create = reinterpret_cast<void*>(&Spawn);
    addresses.probe_blast_blood = addresses.probe_combo = reinterpret_cast<void*>(&Enter);
    addresses.probe_bandit_apply = reinterpret_cast<void*>(&Apply);
    addresses.probe_hit_reaction = reinterpret_cast<void*>(&React);
    addresses.probe_blood_tick = reinterpret_cast<void*>(&Update);
    combatprobe::Install();
    EXPECT(callbacks.size() == 6 && Has("6 of 18"));
    combatprobe::Tick(entity.data(), 1000);
    Put(request, 0, definition.data());
    Put(definition, 0x20, std::uint16_t{80});
    Put(request, 0x30, std::array<double,3>{1,2,3});
    Put(request, 0x70, std::array<float,3>{4,5,6});
    Put(component, 0x50, entity.data());
    Put(component, 0x168, block.data());
    Put(component, 0xf8, .5f);
    Put(entity, 0x320, std::uint64_t{0x1234});
    Put(entity, 0x580, std::array<double,3>{7,8,9});
    Put(block, 0x5c, 120.f);
    EXPECT(reinterpret_cast<decltype(&Spawn)>(callbacks.at("throw_create"))(request.data()) == entity.data());
    for (auto name : {"blood", "combo"})
        EXPECT(reinterpret_cast<decltype(&Enter)>(callbacks.at(name))(component.data(), nullptr, nullptr, info.data()) == info.data());
    reinterpret_cast<decltype(&Update)>(callbacks.at("blood_tick"))(component.data(), .6f);
    reinterpret_cast<decltype(&Apply)>(callbacks.at("bandit_apply"))(component.data(), info.data());
    reinterpret_cast<decltype(&React)>(callbacks.at("hit_reaction"))(component.data(), info.data(), 0);
    EXPECT(calls == 6 && !Has("[hit]"));
    // Simulate the original objects disappearing before the next frame.
    entity.fill(0);
    request.fill(0);
    component.fill(0);
    block.fill(0);
    combatprobe::Tick(nullptr, 1200);
    EXPECT(Has("[throw]") && Has("weapon=80 localHeld=80") && Has("pos=1.00 2.00 3.00 velocity?=4.00 5.00 6.00"));
    EXPECT(Has("[blast] blood") && Has("pos=7.00 8.00 9.00") && Has("timer expired"));
    EXPECT(Has("[melee] combo") && Has("[hit] reaction") && Has("target=1234") && Has("faint 120.0->95.0"));
    for (int i = 0; i < 130; ++i) combatprobe::Melee("burst", nullptr);
    combatprobe::Tick(nullptr, 11000);
    EXPECT(Has("2 samples dropped"));
    std::puts("Combat probes passed");
}
