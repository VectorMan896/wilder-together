#include "mod/combatprobe.hpp"

#include <windows.h>
#include <intrin.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <utility>

#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/throws.hpp"
#include "mod/weapons.hpp"

namespace ds2coop::combatprobe {
namespace {
using U64 = std::uint64_t;
using XYZ = std::array<double, 3>;
using Vec = std::array<float, 3>;
using Gauges = std::array<float, 4>;
enum Kind { launch, blast, expiry, move, apply, reaction, kinds };
struct Event {
    Event() = default;
    explicit Event(Kind k, const char* text = "") : kind(k), label(text), ms(GetTickCount64()), thread(GetCurrentThreadId()) {}
    Kind kind{};
    const char* label = "";
    U64 ms = 0, target = 0, attacker = 0;
    DWORD thread = 0;
    void *entity = nullptr, *object = nullptr, *source = nullptr;
    unsigned id = 0, held = 0, caller = 0;
    XYZ pos{};
    Vec vector{};
    Gauges before{}, after{};
    unsigned state = 0, next = 0;
    bool valid = false;
};

// Workers snapshot values only. Never dereference a captured address on a later frame.
SRWLOCK lock = SRWLOCK_INIT;
Event queue[128]{};
unsigned head = 0, count = 0;
std::atomic<unsigned> lost{}, held{};
std::atomic<void*> player{};
std::uintptr_t base;

template<class T> T Read(const void* p, unsigned offset) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + offset, &v, sizeof(v));
    return v;
}

void Record(Event& e) {
    e.held = held.load(std::memory_order_relaxed);
    if (!TryAcquireSRWLockExclusive(&lock)) {
        ++lost;
        return;
    }
    if (count < std::size(queue)) {
        queue[(head + count) % std::size(queue)] = e;
        ++count;
    } else ++lost;
    ReleaseSRWLockExclusive(&lock);
}

using Spawn = void*(__fastcall*)(void*);
Spawn create;
void* __fastcall Throw(void* params) {
    Event e{launch};
    e.caller = static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - base);
    e.source = Read<void*>(params, 0x20);
    e.object = Read<void*>(params, 0x28);
    e.id = Read<std::uint16_t>(Read<void*>(params, 0), 0x20);
    e.pos = Read<XYZ>(params, 0x30);
    e.vector = Read<Vec>(params, 0x70);
    e.entity = throws::OnCreate(params, create);  // also sends your throws and keeps the others' copies harmless
    Record(e);
    return e.entity;
}

using Entry = void*(__fastcall*)(void*, void*, void*, void*);
constexpr const char* names[] = {"blood","smoke","slip","tranquilizer","gas","multi",
    "combo","glove combo","kick","tackle","cargo punch","melee weapon","rider kick","back attack"};
Entry entries[std::size(names)]{};
template<unsigned I> void* __fastcall Enter(void* self, void* b, void* c, void* d) {
    if constexpr (I < 6) {
        Event e{blast, names[I]};
        e.object = self;
        e.entity = Read<void*>(self, 0x50);
        e.pos = Read<XYZ>(e.entity, 0x580);
        e.id = Read<std::uint16_t>(Read<void*>(e.entity, 0x4e0), 0x20);
        void* result = entries[I](self, b, c, d);
        if constexpr (I == 0) {
            e.before = {Read<float>(self, 0xe8), Read<float>(self, 0xf8),
                        Read<float>(self, 0xfc), Read<float>(self, 0xdc)};
        }
        Record(e);
        return result;
    } else {
        void* result = entries[I](self, b, c, d);
        Melee(names[I], self);
        return result;
    }
}

using Update = void(__fastcall*)(void*, float);
Update update;
void __fastcall Cloud(void* self, float dt) {
    const float old = Read<float>(self, 0xf8);
    update(self, dt);
    if (old > 0 && Read<float>(self, 0xf8) <= 0) {
        Event e{expiry};
        e.object = self;
        e.entity = Read<void*>(self, 0x50);
        Record(e);
    }
}

bool Snapshot(void* comp, Gauges& out) {
    auto* block = Read<const char*>(comp, 0x168);
    if (!block) return false;
    for (unsigned i = 0; i < out.size(); ++i)
        if (!game::ReadMemory(block + 0x34 + 0x28 * i, &out[i], sizeof(float))) return false;
    return true;
}

Event Hit(Kind kind, void* comp, void* info) {
    Event e{kind};
    e.object = info;
    e.entity = Read<void*>(comp, 0x50);
    e.target = Read<U64>(e.entity, 0x320);
    e.attacker = Read<U64>(info, 0xb0);
    e.id = Read<unsigned>(info, 0xa8);
    e.vector = Read<Vec>(info, 0x50);
    return e;
}

using Apply = void(__fastcall*)(void*, void*);
using React = void(__fastcall*)(void*, void*, std::uintptr_t);
Apply damage;
React react;
void __fastcall Damage(void* comp, void* info) {
    Event e = Hit(apply, comp, info);
    e.valid = Snapshot(comp, e.before);
    e.state = Read<std::uint16_t>(comp, 0xabc);
    damage(comp, info);
    e.valid = e.valid && Snapshot(comp, e.after);
    e.next = Read<std::uint16_t>(comp, 0xabc);
    Record(e);
}
void __fastcall Reaction(void* comp, void* info, std::uintptr_t arg) {
    Event e = Hit(reaction, comp, info);
    react(comp, info, arg);
    Record(e);
}

void Print(const Event& e) {
    static unsigned lines[kinds]{};
    const unsigned n = ++lines[e.kind];
    if (n > 250) {
        if (n == 251) LOG("[combat] kind %u capped after 250 lines", unsigned(e.kind));
        return;
    }
    const auto& v = e.vector;
    const auto& p = e.pos;
    if (e.kind == launch) {
        LOG("[throw] t=%llu caller=+%X weapon=%u localHeld=%u source=%p weaponEntity=%p result=%p pos=%.2f %.2f %.2f velocity?=%.2f %.2f %.2f",
            e.ms, e.caller, e.id, e.held, e.source, e.object, e.entity, p[0],p[1],p[2], v[0],v[1],v[2]);
    } else if (e.kind == blast) {
        LOG("[blast] %s t=%llu weapon=%u entity=%p component=%p pos=%.2f %.2f %.2f",
            e.label, e.ms, e.id, e.entity, e.object, p[0],p[1],p[2]);
        if (e.label == names[0])
            LOG("[blast] blood fields component=%p radiusScale?=%.3f timer=%.3f ramp?=%.3f dc=%.3f",
                e.object, e.before[0], e.before[1], e.before[2], e.before[3]);
    } else if (e.kind == expiry) {
        LOG("[blast] timer expired t=%llu entity=%p component=%p", e.ms, e.entity, e.object);
    } else if (e.kind == move) {
        LOG("[melee] %s t=%llu tid=%lu state=%p state98=%p localHeld=%u localEntity=%p",
            e.label, e.ms, e.thread, e.object, e.source, e.held, e.entity);
    } else {
        LOG("[hit] %s t=%llu tid=%lu target=%llX entity=%p attacker=%llX attack=%08X info=%p direction=%.2f %.2f %.2f",
            e.kind == apply ? "apply" : "reaction", e.ms, e.thread, e.target, e.entity, e.attacker, e.id, e.object,
            v[0],v[1],v[2]);
        if (e.kind == apply && e.valid) {
            const auto &a = e.before, &b = e.after;
            LOG("[hit] gauges target=%llX life %.1f->%.1f faint %.1f->%.1f sleep %.1f->%.1f restrain %.1f->%.1f state %04X->%04X",
                e.target, a[0],b[0], a[1],b[1], a[2],b[2], a[3],b[3], e.state, e.next);
        }
    }
}
}  // namespace

void Melee(const char* name, void* state) {
    Event e{move, name};
    e.entity = player.load();
    e.object = state;
    e.source = Read<void*>(state, 0x98);
    Record(e);
}

void Tick(void* entity, unsigned long long now) {
    static U64 sampled = 0;
    if (player.exchange(entity) != entity || now - sampled >= 100) {
        held = entity ? game::HeldWeaponId(entity) : 0;
        sampled = now;
    }
    Event batch[12]{};
    unsigned size = 0;
    AcquireSRWLockExclusive(&lock);
    while (count && size < std::size(batch)) {
        batch[size++] = queue[head];
        head = (head + 1) % std::size(queue);
        --count;
    }
    ReleaseSRWLockExclusive(&lock);
    for (unsigned i = 0; i < size; ++i) Print(batch[i]);
    static U64 report = 0;
    if (now - report >= 10000) {
        if (const auto n = lost.exchange(0)) LOG("[combat] %u samples dropped (busy/full)", n);
        report = now;
    }
}

void Install() {
    base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    const auto& a = game::Get();
    void* const targets[] = {a.probe_blast_blood, a.probe_blast_smoke, a.probe_blast_slip, a.probe_blast_tranq,
        a.probe_blast_gas, a.probe_blast_multi, a.probe_combo, a.probe_glove_combo, a.probe_kick, a.probe_tackle,
        a.probe_baggage_punch, a.probe_melee_weapon, a.probe_rider_kick, a.probe_back_attack};
    int made = 0;
    [&]<std::size_t... I>(std::index_sequence<I...>) {
        ((made += hooks::Create(names[I], targets[I], &Enter<I>, &entries[I])), ...);
    }(std::make_index_sequence<std::size(names)>{});
    static_assert(std::size(targets) == std::size(names));
    made += hooks::Create("throw_create", a.probe_throw_create, &Throw, &create);
    made += hooks::Create("blood_tick", a.probe_blood_tick, &Cloud, &update);
    made += hooks::Create("bandit_apply", a.probe_bandit_apply, &Damage, &damage);
    made += hooks::Create("hit_reaction", a.probe_hit_reaction, &Reaction, &react);
    LOG("[combat] %d of %zu grenade/melee hooks made (log only)", made, std::size(names) + 4);
}
}  // namespace ds2coop::combatprobe
