#include "mod/worldsync.hpp"

#include <windows.h>

#include <atomic>
#include <mutex>
#include <optional>

#include "mod/constructprobe.hpp"
#include "mod/log.hpp"
#include "mod/session.hpp"
#include "mod/signprobe.hpp"
#include "mod/visit.hpp"
#include "mod/worldshare.hpp"

namespace ds2coop::worldsync {
namespace {

constexpr unsigned long long kEveryMs = 50, kAwayMs = 30000;  // a short drop does not count as leaving

std::uint32_t Random() { return static_cast<std::uint32_t>(GetTickCount64() * 2654435761u) ^ GetCurrentProcessId() * 40503u; }

std::mutex g_lock;  // never held while constructprobe or signprobe is called: they hold their own when they call here
std::optional<net::ListHost> g_host;
std::optional<net::ListGuest> g_guest;
bool g_published = false;  // host: a world was looked at. Until then there is no list, not an empty one
std::atomic<bool> g_in{false};
std::atomic<unsigned> g_worlds{0};
// Frame thread only.
unsigned long long g_next_ms = 0, g_away_ms = 0, g_differs_ms = 0;
std::uint32_t g_connection[4] = {};

net::ListHost& HostLocked() {
    if (!g_host) g_host.emplace(Random());
    return *g_host;
}

void Give(int player, const net::WorldEvent& e, bool add) {
    if (e.kind == net::EventKind::structure) constructprobe::Apply(player, e, add);
    else if (e.kind == net::EventKind::sign) signprobe::Apply(player, e);
    else if (e.kind == net::EventKind::station) constructprobe::ApplyStation(player, e);
    else if (e.kind == net::EventKind::world) worldshare::Asked(player, e);
}

void GiveChanges(std::vector<net::ListGuest::Change>* changes) {
    for (net::ListGuest::Change& c : *changes) {
        if (c.removed) c.events.resize(1), c.events[0].flag = 1;
        const bool sign = c.events[0].kind == net::EventKind::sign;
        for (const net::WorldEvent& e : c.events) Give(sign ? c.player : 0, e, true);
    }
    changes->clear();
}

void Leave(const char* why) {
    std::vector<net::ListGuest::Change> changes;
    {
        std::lock_guard<std::mutex> l(g_lock);
        if (!g_guest) return;
        g_guest->Forget(&changes);
        g_guest.reset();
    }
    g_in = false, g_away_ms = 0;
    LOG("[world] you left the host's world (%s): its %zu item(s) go, yours come back", why, changes.size());
    GiveChanges(&changes);
}

// Another world comes in this one's place: what stands here goes with it, and the host's whole list is asked for again there.
void Restart() {
    std::vector<net::ListGuest::Change> changes;
    {
        std::lock_guard<std::mutex> l(g_lock);
        if (!g_guest) return;
        g_guest->Forget(&changes);
        g_guest.reset();
    }
    g_in = false, g_away_ms = g_differs_ms = 0;
    LOG("[world] a copy of the host's world comes: its list starts over");
    std::erase_if(changes, [](const net::ListGuest::Change& c) { return c.events.empty() || c.events[0].kind == net::EventKind::structure; });
    GiveChanges(&changes);
    constructprobe::NewHost(true);
}

void HostTick(unsigned long long now) {
    std::vector<net::Ask> asks;
    {
        std::lock_guard<std::mutex> l(g_lock);
        net::ListHost& host = HostLocked();
        for (int slot = 1; slot < 4; ++slot)
            if (const std::uint32_t c = session::FloorGuestConnection(slot); c != g_connection[slot]) g_connection[slot] = c, host.Gone(slot);
        for (const session::ListMessage& m : session::TakeList()) host.OnMessage(m.player, m.bytes, &asks);
    }
    for (const net::Ask& a : asks)
        for (net::WorldEvent e : a.events) {
            if (a.op == net::AskOp::remove) e.flag = 1;
            Give(a.peer, e, a.op == net::AskOp::add);
        }
    if (now < g_next_ms) return;
    g_next_ms = now + kEveryMs;
    std::lock_guard<std::mutex> l(g_lock);
    if (!g_published) return;
    for (int slot = 1; slot < 4; ++slot)
        if (session::PlayerConnected(slot)) session::SendList(slot, g_host->Take(slot, now));
}

void GuestTick(unsigned long long now) {
    if (visit::Apart()) {
        Restart();
        session::TakeList();
        return;
    }
    if (!session::PlayerConnected(0)) {
        if (!g_away_ms) g_away_ms = now;
        else if (now - g_away_ms > kAwayMs) Leave("not connected for 30 s");
        session::TakeList();
        return;
    }
    g_away_ms = 0;
    for (const session::ListMessage& m : session::TakeList()) {
        std::vector<net::ListGuest::Change> changes;
        bool new_host = false;
        {
            std::lock_guard<std::mutex> l(g_lock);
            if (!g_guest) g_guest.emplace(Random());
            g_guest->OnMessage(m.bytes, &changes, &new_host);
        }
        if (new_host) g_in = false;  // what the old host had goes as at leaving, not as taken down
        GiveChanges(&changes);
        if (new_host) constructprobe::NewHost();
    }
    if (now < g_next_ms) return;
    g_next_ms = now + kEveryMs;
    std::lock_guard<std::mutex> l(g_lock);
    if (!g_guest) return;
    const bool synced = g_guest->Synced();
    if (synced && !g_in) {
        ++g_worlds, g_in = true;
        LOG("[world] in step with the host's world: %zu item(s)", g_guest->Size());
    }
    if (synced && g_differs_ms && now - g_differs_ms > 1000)
        LOG("[world] in step with the host again after %.1f s: %zu item(s)", (now - g_differs_ms) / 1000.0, g_guest->Size());
    if (synced) g_differs_ms = 0;
    else if (!g_differs_ms) g_differs_ms = now;
    session::SendList(0, g_guest->Take(now));
}

}  // namespace

std::uint32_t NewId() {
    std::lock_guard<std::mutex> l(g_lock);
    return HostLocked().NewId();
}

void Publish(Source source, const std::vector<net::ListItem>& items) {
    std::lock_guard<std::mutex> l(g_lock);
    HostLocked().Set(source, items);
    g_published |= source == kStructures;
}

void Ask(net::AskOp op, std::vector<net::WorldEvent> events) {
    if (visit::Apart()) return;  // what you do in your own world until the host's stands
    std::lock_guard<std::mutex> l(g_lock);
    if (g_guest) g_guest->Add(op, std::move(events));
}

bool HostWorld() { return g_in.load(); }
unsigned HostWorlds() { return g_worlds.load(); }

void Tick(unsigned long long now) {
    if (!session::Active()) Leave("the session ended");
    else if (session::MyPlayer() == 0) Leave("you are the host now"), HostTick(now);
    else GuestTick(now);
}

}  // namespace ds2coop::worldsync
