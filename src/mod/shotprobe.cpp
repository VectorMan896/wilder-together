#include "mod/shotprobe.hpp"
#include "mod/vehicle-combat.hpp"

#include <windows.h>

#include <intrin.h>

#include <atomic>
#include <string>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>

#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/shots.hpp"
#include "mod/truckguns.hpp"

namespace ds2coop::shotprobe {
namespace {

using FireFn = std::uint64_t(__fastcall*)(void* self, void* msg);
FireFn g_fire = nullptr;
std::atomic<unsigned> g_held{0};  // the weapon id the local player holds (frame.cpp)
std::atomic<int> g_logged_other{0}, g_logged_yours{0};
constexpr int kMaxOther = 10, kMaxYours = 30;  // enemies' guns go through the same handler: most lines for yours

template <class T>
T Rd(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}

// Which of your inventory's weapon entries holds `entity` (DSPlayerInventoryComponent [player+0x56D0]: entries at
// +0xC0 + i * 0x40, +0x20 the DSWeaponEntity), or 0.
int YourEntry(const void* entity) {
    const void* inv = Rd<const void*>(game::LocalPlayerEntity(), 0x56D0);
    for (int i = 1; inv && entity && i < 0x60; ++i)
        if (Rd<const void*>(inv, 0xC0 + static_cast<std::size_t>(i) * 0x40 + 0x20) == entity) return i;
    return 0;
}

void LogFire(void* self) {
    const void* owner = Rd<const void*>(self, 0x30);
    const int entry = YourEntry(owner);
    std::atomic<int>& n = entry ? g_logged_yours : g_logged_other;
    if (n.load() >= (entry ? kMaxYours : kMaxOther) || n.fetch_add(1) >= (entry ? kMaxYours : kMaxOther)) return;
    const void* def = entry ? Rd<const void*>(owner, 0x2180) : nullptr;
    LOG("[shot] fire asked: %s %p, its +0x30 %s %p%s%u", game::ClassName(self), self, owner ? game::ClassName(owner) : "-",
        owner, entry ? ": your weapon entry, weapon id " : ": not one of your weapons", entry ? Rd<std::uint16_t>(def, 0x20) : 0u);
}

std::uint64_t __fastcall FireDetour(void* self, void* msg) {
    if (!shots::Replaying()) {
        static std::atomic<unsigned> ride_requests{}, sticky_requests{};
        auto seat=ridefire::parent.load();
        bool candidate=g_held.load()==19;
        auto& requests=candidate?sticky_requests:ride_requests;
        if ((seat || candidate) && requests.load()<32 && requests.fetch_add(1)<32)
            LOG("[ride-fire] request while seated=%d held=%u owner-is-seat=%d (origin unknown)",
                int(seat!=nullptr),g_held.load(),int(seat && Rd<const void*>(self,0x30)==seat));
    }
    if (g_logged_other.load() < kMaxOther || g_logged_yours.load() < kMaxYours) {
        __try {
            LogFire(self);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            LOG("[shot] a fire request could not be read");
        }
    }
    return g_fire(self, msg);
}

// ---- Step 2 (2026-12-11): DSBulletSystem's add-a-bullet (0x1FA81B0) ----
// The fire handler above logged nothing in a whole evening of shooting: guns do not fire through it. Every bullet goes
// through bullet_add. 2026-12-11 test: one site (+0x2010EAF), 376 bullets from a machine gun (180) and an assault
// rifle. 2026-12-11 22:39-22:52 (23 guns, docs/re/gun-shots.md): record +0x70 is the firing gun's weapon id, +0x72..
// +0x76 its ammo ids. Each bullet is filed by who fired it (you / others), the gun (+0x70) and ammo (+0x72): the
// first 2 of each kind in full with one decoded line, and the counts every 30 s.
using AddFn = std::uint64_t(__fastcall*)(void* a1, const void* params);
AddFn g_add = nullptr;
SRWLOCK g_site_lock = SRWLOCK_INIT;

std::atomic<void*> g_me{nullptr};  // the local player entity, as the game thread saw it last
struct Site {
    std::uintptr_t rva;
    bool yours;  // fired by your player entity (a1)
    unsigned held;           // your held weapon id when it was fired
    std::uint64_t kind;      // the four u16 at record +0x70: gun weapon id, ammo ids
    unsigned n, dumped;
};
Site g_sites[24] = {};
unsigned g_site_n = 0;
unsigned long long g_count_ms = 0;

void DumpBullet(std::uintptr_t rva, void* a1, const void* p, unsigned n) {
    std::uint8_t b[0x120];
    if (!game::ReadMemory(p, b, sizeof(b))) return;
    game::WorldTransform t{};
    const bool me = game::GetWorldTransform(game::LocalPlayerEntity(), &t);
    LOG("[shot] bullet from DS2.exe+%llX (#%u of its kind, thread %lu): a1 %p (%s); you at %.2f %.2f %.2f%s",
        static_cast<unsigned long long>(rva), n, GetCurrentThreadId(), a1, a1 ? game::ClassName(a1) : "-",
        me ? t.pos[0] : 0.0, me ? t.pos[1] : 0.0, me ? t.pos[2] : 0.0, me ? "" : " (?)");
    double start[3];
    float vel[3], f_a4, f_a8;
    std::uint16_t ids[4];
    std::uint32_t u100;
    std::memcpy(start, b + 0x78, 24), std::memcpy(vel, b + 0x90, 12), std::memcpy(ids, b + 0x70, 8);
    std::memcpy(&f_a4, b + 0xAC, 4), std::memcpy(&f_a8, b + 0xB0, 4), std::memcpy(&u100, b + 0x108, 4);
    LOG("[shot]   decoded: start %.2f %.2f %.2f, velocity %.1f %.1f %.1f (%.0f m/s), gun %u, ammo %u %u %u, "
        "flags %08X, +AC %.4f, +B0 %.2f, +108 %u",
        start[0], start[1], start[2], vel[0], vel[1], vel[2],
        std::sqrt(double(vel[0]) * vel[0] + double(vel[1]) * vel[1] + double(vel[2]) * vel[2]), ids[0], ids[1], ids[2],
        ids[3], *reinterpret_cast<const std::uint32_t*>(b + 4), f_a4, f_a8, u100);
    for (int row = 0; row < 0x120; row += 0x30) {
        char line[0x30 * 3 + 1];
        for (int i = 0; i < 0x30; ++i) std::snprintf(line + i * 3, 4, "%02X ", b[row + i]);
        LOG("[shot]   +%03X %s", row, line);
    }
}

void SafeDump(std::uintptr_t rva, void* a1, const void* params, unsigned n) {
    __try {
        DumpBullet(rva, a1, params, n);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

std::uint64_t __fastcall AddDetour(void* a1, const void* params) {
    static const auto image = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    const std::uintptr_t rva = reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - image;
    unsigned n = 0;
    bool dump = false, counts = false;
    std::uint64_t kind = 0;
    game::ReadMemory(static_cast<const char*>(params) + 0x70, &kind, sizeof(kind));
    // 2026-12-12 (ab8a85b): your own shots came out as "someone else's, held 0": the shooter (a DSPlayerEntity) was not
    // the frame's local entity pointer. A DSPlayerEntity firing the gun you hold counts as yours too (with no partner
    // copies firing yet, the only player entity that shoots is you).
    const unsigned now_held = g_held.load(std::memory_order_relaxed);
    // The shooter: a1, or the record's +0x08 (shotgun pellets come with an a1 that is not an entity, 2026-12-12).
    void* shooter = nullptr;
    game::ReadMemory(static_cast<const char*>(params) + 8, &shooter, sizeof(shooter));
    void* const me = g_me.load(std::memory_order_relaxed);
    const bool yours = !shots::Replaying() && ((a1 && a1 == me) || (shooter && shooter == me) ||
                       (now_held && (kind & 0xFFFF) == now_held &&
                        ((a1 && std::strcmp(game::ClassName(a1), ".?AVDSPlayerEntity@@") == 0) ||
                         (shooter && std::strcmp(game::ClassName(shooter), ".?AVDSPlayerEntity@@") == 0))));
    const auto seat=ridefire::parent.load();
    const auto source=ridefire::Classify(shots::Replaying(),seat,a1,shooter,yours,unsigned(kind&0xFFFF));
    if (source!=ridefire::Source::ignore) {
        static std::atomic<unsigned> seen[static_cast<unsigned>(ridefire::Source::count)]{};
        auto& count=seen[static_cast<unsigned>(source)];
        if (count.load()<48 && count.fetch_add(1)<48)
            LOG("[ride-fire] bullet %s seat=%d seat-match=%d local=%d held=%u gun=%u ammo=%u/%u/%u caller=%llX",
                ridefire::Label(source),int(seat!=nullptr),int(source==ridefire::Source::vehicle),
                int(yours),now_held,unsigned(kind&65535),unsigned((kind>>16)&65535),unsigned((kind>>32)&65535),
                unsigned(kind>>48),static_cast<unsigned long long>(rva));
    }
    const unsigned held = yours ? now_held : 0;
    if (yours || (!shots::Replaying() && truckguns::OnBullet(shooter, unsigned(kind & 0xFFFF), params))) shots::OnYourBullet(params);  // to the other players (issue #7)
    AcquireSRWLockExclusive(&g_site_lock);
    Site* s = nullptr;
    for (unsigned i = 0; i < g_site_n; ++i)
        if (g_sites[i].rva == rva && g_sites[i].yours == yours && g_sites[i].held == held && g_sites[i].kind == kind)
            s = &g_sites[i];
    if (!s && g_site_n < 24) s = &g_sites[g_site_n++], *s = Site{rva, yours, held, kind, 0, 0};
    if (s) {
        n = ++s->n;
        if (s->dumped < 2) ++s->dumped, dump = true;
    }
    const unsigned long long now = GetTickCount64();
    if (now - g_count_ms >= 30000) counts = true, g_count_ms = now;
    std::string text;
    if (counts) {
        char b[112];
        for (unsigned i = 0; i < g_site_n; ++i) {
            const Site& x = g_sites[i];
            std::snprintf(b, sizeof(b), "%s+%llX %s held %u gun %u ammo %u %u %u x%u", i ? "; " : "",
                          static_cast<unsigned long long>(x.rva), x.yours ? "yours" : "others", x.held,
                          unsigned(x.kind & 0xFFFF), unsigned(x.kind >> 16 & 0xFFFF), unsigned(x.kind >> 32 & 0xFFFF),
                          unsigned(x.kind >> 48), x.n);
            text += b;
        }
    }
    ReleaseSRWLockExclusive(&g_site_lock);
    if (dump) {
        if (n == 1) LOG("[shot] a new kind of bullet: %s, weapon id %u held, gun %u ammo %u", yours ? "yours" : "someone else's", held, unsigned(kind & 0xFFFF), unsigned(kind >> 16 & 0xFFFF));
        SafeDump(rva, a1, params, n);
        // The record's weak pointers (+0x08, +0x28, +0x48: {target, prev, next, self}) and counted object (+0x68):
        // what they hold, for firing a bullet from a copy (docs/re/gun-shots.md, "The record's pointers").
        const char* r = static_cast<const char*>(params);
        void* t[4] = {};
        for (int k = 0; k < 3; ++k) game::ReadMemory(r + 0x08 + 0x20 * k, &t[k], 8);
        game::ReadMemory(r + 0x68, &t[3], 8);
        LOG("[shot] its pointers: +08 %p %s; +28 %p %s; +48 %p %s; +68 %p %s (a1 %p, you %p)", t[0],
            t[0] ? game::ClassName(t[0]) : "-", t[1], t[1] ? game::ClassName(t[1]) : "-", t[2],
            t[2] ? game::ClassName(t[2]) : "-", t[3], t[3] ? game::ClassName(t[3]) : "-", a1, me);
    }
    if (counts) LOG("[shot] bullets so far by site: %s", text.c_str());
    return g_add(a1, params);
}

}  // namespace

void NoteHeld(unsigned short weapon_id, void* local_entity) {
    g_me.store(local_entity, std::memory_order_relaxed);
    if (g_held.exchange(weapon_id, std::memory_order_relaxed) != weapon_id)
        LOG("[shot] you now hold weapon id %u%s (your entity %p)", weapon_id, weapon_id ? "" : " (none)", local_entity);
}

void Install() {
    if (void* b = game::Get().bullet_add) {
        const bool ok = hooks::Create("bullet_add", b, &AddDetour, &g_add);
        LOG("[shot] %s", ok ? "bullet probe on: every bullet's calling site is logged (log only)"
                            : "the bullet hook failed");
    } else {
        LOG("[shot] DSBulletSystem's add-a-bullet was not found: bullets are not logged");
    }
    void* at = game::Get().weapon_fire_request;
    if (!at) {
        LOG("[shot] the weapon fire handler was not found: shots are not logged");
        return;
    }
    const bool ok = hooks::Create("weapon_fire_request", at, &FireDetour, &g_fire);
    LOG("[shot] %s", ok ? "probe on: fire requests are logged (issue #7, log only)" : "the hook failed: shots are not logged");
}

}  // namespace ds2coop::shotprobe
