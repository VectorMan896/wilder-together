#include "mod/envprobe.hpp"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"

namespace ds2coop::envprobe {
namespace {

using DieFn = void(__fastcall*)(void* self, void* msg);
DieFn g_die = nullptr;
std::atomic<int> g_logged{0};
constexpr int kMaxLogged = 80;

template <class T>
T Rd(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}

void Guid(const void* obj, char* out, std::size_t size) {
    std::uint64_t q[2] = {};
    if (!obj || !game::ReadMemory(static_cast<const char*>(obj) + 0x10, q, sizeof(q))) {
        std::snprintf(out, size, "-");
        return;
    }
    std::snprintf(out, size, "%016llX%016llX", static_cast<unsigned long long>(q[0]), static_cast<unsigned long long>(q[1]));
}

// The game's transform getter, with this probe's own guard: game::GetWorldTransform turns the player features off
// after one fault, and the owner here may not be an entity.
using TransformFn = void(__fastcall*)(game::WorldTransform* out, const void* entity);
bool OwnTransform(const void* entity, game::WorldTransform* out) {
    void* fn = game::Get().entity_get_world_transform;
    if (!fn) return false;
    __try {
        reinterpret_cast<TransformFn>(fn)(out, entity);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::atomic<int> g_damage_logged{0};
SRWLOCK g_seen_lock = SRWLOCK_INIT;
const void* g_seen[512];
int g_seen_n = 0;
using DamageFn = void(__fastcall*)(void* self, void* msg);
DamageFn g_damage = nullptr;

void LogDie(void* self, const char* what) {
    const void* owner = Rd<const void*>(self, 0x30);
    const char* owner_class = owner ? game::ClassName(owner) : "-";
    char guid[40], res_guid[40];
    Guid(owner, guid, sizeof(guid));
    const void* node = Rd<const void*>(owner, 0x68);
    const void* entry = Rd<const void*>(node, 0);
    const void* res = Rd<const void*>(entry, 0x20);
    Guid(res, res_guid, sizeof(res_guid));
    game::WorldTransform t{};
    const bool pos = owner && owner_class && std::strstr(owner_class, "Entity") && OwnTransform(owner, &t);
    char where[80] = "position not known";
    if (pos) std::snprintf(where, sizeof(where), "at %.1f, %.1f, %.1f", t.pos[0], t.pos[1], t.pos[2]);
    LOG("[env] %s: %s %p (GUID %s), resource %s (GUID %s), %s; component %s",
        what, owner_class ? owner_class : "?", owner, guid, res ? game::ClassName(res) : "-", res_guid, where,
        game::ClassName(self));
}

void __fastcall DieDetour(void* self, void* msg) {
    if (g_logged.load() < kMaxLogged && g_logged.fetch_add(1) < kMaxLogged) {
        __try {
            LogDie(self, "destroyed");
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            LOG("[env] a destroyed thing could not be read");
        }
    }
    g_die(self, msg);
}

// The first hit on each destructible owner (issue #9: cacti never die through MsgEntityDie; does a hit reach them?).
void __fastcall DamageDetour(void* self, void* msg) {
    if (g_damage_logged.load() < 150) {
        const void* owner = Rd<const void*>(self, 0x30);
        bool fresh = false;
        AcquireSRWLockExclusive(&g_seen_lock);
        bool seen = false;
        for (int i = 0; i < g_seen_n; ++i) seen |= g_seen[i] == owner;
        if (!seen && g_seen_n < 512) g_seen[g_seen_n++] = owner, fresh = true;
        ReleaseSRWLockExclusive(&g_seen_lock);
        if (fresh) {
            g_damage_logged.fetch_add(1);
            __try {
                LogDie(self, "hit (first time)");
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                LOG("[env] a hit thing could not be read");
            }
        }
    }
    g_damage(self, msg);
}

}  // namespace

void Install() {
    if (void* dmg = game::Get().destructibility_damage)
        LOG("[env] hit watch %s", hooks::Create("destructibility_damage", dmg, &DamageDetour, &g_damage) ? "made" : "failed");
    void* at = game::Get().destructibility_die;
    if (!at) {
        LOG("[env] the Destructibility die handler was not found: destroyed things are not logged");
        return;
    }
    const bool ok = hooks::Create("destructibility_die", at, &DieDetour, &g_die);
    LOG("[env] %s", ok ? "probe on: each destroyed thing is logged (issue #9, log only)" : "the hook failed: destroyed things are not logged");
}

}  // namespace ds2coop::envprobe
