// Includes code from Stranded Together 2 by TrollTaylor, https://github.com/TrollTaylor/stranded-together-2
// Copyright (C) 2026 TrollTaylor and contributors, GPL-3.0. Used here, changed for this mod: the steps of visiting a copied world (native/mod/transfer.cpp). Details: THIRD-PARTY-NOTICES.txt.
#include "mod/visit.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <fstream>
#include <memory>
#include <mutex>
#include <thread>

#include "mod/feed.hpp"
#include "mod/floor.hpp"
#include "mod/files.hpp"
#include "mod/game.hpp"
#include "mod/log.hpp"
#include "mod/saves.hpp"
#include "mod/ownlook.hpp"
#include "mod/session.hpp"
#include "mod/truckowner.hpp"
#include "mod/vehicleprobe.hpp"
#include "mod/visit_rules.hpp"
#include "mod/worldslot.hpp"
#include "net/worldcopy.hpp"

namespace ds2coop::visit {
namespace {

using worldslot::Save;

constexpr std::uint32_t kTestWorld = 1;
constexpr std::uint32_t kNowhere = ~0u;       // while a world loads or goes: no order of the host's counts
constexpr unsigned long long kWaitMs = 20000;   // for a good moment: a host in a fight would wait for ever
constexpr unsigned long long kFreshMs = 15000;  // a copy this new serves the next guest too
constexpr const char* kStates[] = {"off", "asking", "unpacking", "ready", "loading", "here", "leaving"};

std::atomic<bool> g_visiting{false};
std::atomic<bool> g_here{false}, g_again{false}, g_apart{false};
std::atomic<State> g_state{State::off};
std::atomic<Test> g_ask{Test::none};
std::mutex g_mutex;
std::string g_note;             // under g_mutex

// Packing and unpacking take a few hundred ms: on a thread of their own, one at a time.
struct Work {
    std::atomic<bool> done{false};
    Save save;                  // the save as the game knows it
    std::vector<std::uint8_t> packed;
    std::uint32_t world = 0;
    std::string error;
};

std::array<std::uint64_t, 5> g_likes{};  // under g_mutex: of visits, not given at home yet
bool g_likes_new = false;                 // not in the file yet

// Game thread only.
Visit g_visit;
std::shared_ptr<Work> g_unpacking;
std::uint32_t g_copy_world = 0;       // the number of g_world
struct Host {                         // giving this world to guests
    unsigned waiting = 0;             // a bit per player
    unsigned long long since = 0, made = 0, sent[session::kMaxPlayers] = {};
    bool copying = false;
    std::uint32_t copy_of = 0, world = 0, reloads = 0;
    std::array<std::uint64_t, 4> next_vehicles{};  // when the copy was made
    std::shared_ptr<Work> packing;
    std::shared_ptr<const std::vector<std::uint8_t>> packed;  // of `world`, made at `made`
} g_host;
std::shared_ptr<const Save> g_world;  // the one to load
bool g_testing = false;               // the test's visit
bool g_unload = false;                // arrived, still with the copies of the host's cargo
bool g_test_copying = false;
std::shared_ptr<Work> g_test_work;
std::shared_ptr<const Save> g_test_world;  // the test's copy

void Say(const char* text) {
    LOG("[visit] test: %s", text);
    std::lock_guard<std::mutex> l(g_mutex);
    g_note = text;
}

void TestTick(bool ready, bool cutscene) {
    if (g_test_copying) {
        auto work = std::make_shared<Work>();
        const int r = worldslot::PollCopy(&work->save);
        if (!r) return;
        g_test_copying = false;
        if (r < 0) return Say("the copy failed, see the log");
        g_test_work = work;
        std::thread([work] {  // the whole way it goes to a guest
            work->packed = net::PackWorld(&work->save, kTestWorld);
            Save back = net::UnpackWorld(work->packed, &work->world, &work->error);
            if (back != work->save && work->error.empty()) work->error = "it came out different";
            work->done = true;
        }).detach();
    }
    if (g_test_work && g_test_work->done) {
        const auto work = std::exchange(g_test_work, nullptr);
        LOG("[visit] test: %zu KB, packed %zu KB%s%s", work->save.size() / 1024, work->packed.size() / 1024, work->error.empty() ? "" : ", ", work->error.c_str());
        if (work->error.empty()) g_test_world = std::make_shared<const Save>(std::move(work->save)), Say("1 done: this world is copied. Walk on, then press 2");
        else Say("the copy could not be packed, see the log");
    }
    const Test ask = g_ask.exchange(Test::none);
    if (ask == Test::none) return;
    if (!worldslot::Works()) return Say("not possible: a game address is missing");
    if (ask == Test::copy) {
        saves::BackupThenSave(true);
        if (g_visit.state != State::off) return Say("first leave the copied world (3)");
        if (!ready || cutscene || !worldslot::GoodMoment()) return Say("not now: stand still, outside, no enemies");
        g_test_copying = worldslot::StartCopy();
        Say(g_test_copying ? "copying..." : "the game refuses a save now, try again in a moment");
    } else if (ask == Test::load) {
        if (!g_test_world) return Say("first copy this world (1)");
        if (g_visit.state != State::off) return Say("you are in the copy already");
        g_testing = true, g_world = g_test_world, g_visit = {}, g_visit.state = State::ready;
        Say("loading the copy: you go back to where you pressed 1");
    } else if (g_testing) {
        g_testing = false;
        Say("leaving: the title screen comes. Continue there, then look at your save");
    }
}

void SendCopy(unsigned long long now) {
    for (int p = 1; p < session::kMaxPlayers; ++p)
        if (g_host.waiting >> p & 1) {
            session::SendWorld(p, g_host.packed), g_host.sent[p] = now;
            truckowner::Copied(p, g_host.next_vehicles);
            feed::Post("%s is joining your world", session::DisplayName(p).c_str());
        }
    g_host.waiting = 0;
}

void HostTick(unsigned long long now, bool ready, bool cutscene) {
    const bool hosting = session::Active() && session::MyPlayer() == 0;
    if (!hosting) g_host.waiting = 0;
    if (const unsigned asks = hosting ? session::TakeWorldAsks() : 0)
        for (int p = 1; p < session::kMaxPlayers; ++p)
            if ((asks >> p & 1) && now - g_host.sent[p] > 5000) {  // an ask from before the copy came may still arrive
                if (!g_host.waiting) g_host.since = now;
                if (!(g_host.waiting >> p & 1)) {
                    LOG("[visit] guest %d asks for this world", p), floor::GuestLoadsWorld(p);
                    if (vehicleprobe::GuestLoadsWorld(p)) g_host.packed.reset();  // made before those were in it
                }
                g_host.waiting |= 1u << p;
            }
    // The host went back to its last save: a copy of the world before that is no copy of this one.
    if (const auto n = worldslot::Reloads(); n != std::exchange(g_host.reloads, n)) g_host.packing.reset(), g_host.packed.reset();
    if (g_host.copying) {
        auto work = std::make_shared<Work>();
        const int r = worldslot::PollCopy(&work->save);
        if (!r) return;
        g_host.copying = false;
        if (r < 0) return void(g_host.since = now + 5000 - kWaitMs);  // again, 5 s from now at the latest
        g_host.packing = work, work->world = g_host.copy_of, g_host.made = now;
        std::thread([work] {
            work->packed = net::PackWorld(&work->save, work->world);
            work->save = {};
            work->done = true;
        }).detach();
    }
    if (g_host.packing) {
        if (!g_host.packing->done) return;
        const auto work = std::exchange(g_host.packing, nullptr);
        LOG("[visit] this world (%08X) packed: %zu KB", work->world, work->packed.size() / 1024);
        if (!work->packed.empty()) g_host.world = work->world, g_host.packed = std::make_shared<const std::vector<std::uint8_t>>(std::move(work->packed));
    }
    for (int p = 1; p < session::kMaxPlayers; ++p)
        if (!session::PlayerConnected(p)) g_host.waiting &= ~(1u << p);
    if (g_host.packed && (g_host.world != session::World() || now - g_host.made > kFreshMs)) g_host.packed.reset();
    if (!g_host.waiting) return;
    if (g_host.packed) return SendCopy(now);
    if (!worldslot::Works() || !ready || cutscene || worldslot::Busy() || Visiting() || g_test_copying) return;
    if (now - g_host.since < kWaitMs && !worldslot::GoodMoment()) return;
    g_host.copy_of = session::World();
    if (!game::NextVehicleNumbers(&g_host.next_vehicles)) g_host.next_vehicles = {};
    g_host.copying = worldslot::StartCopy();
    if (!g_host.copying) g_host.since = now + 1000 - kWaitMs;
}

std::wstring LikesFile() { return files::Path(L"ds2coop-visit-likes.txt"); }

bool AddLikes(const std::array<std::uint64_t, 5>& likes) {
    void* add = game::Get().add_likes;
    if (!add) return false;
    __try {
        reinterpret_cast<void(__fastcall*)(const std::uint64_t*)>(add)(likes.data());
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The likes of a visit: in the file at once, so that a crash or quitting there does not lose them; given once at home.
void LikesTick(unsigned long long now, bool ready, bool cutscene) {
    static bool s_read = false;
    static unsigned long long s_home = 0;
    std::array<std::uint64_t, 5> likes{};
    bool write = false;
    {
        std::lock_guard<std::mutex> l(g_mutex);
        if (!std::exchange(s_read, true)) {
            std::ifstream f(LikesFile());
            for (auto& x : likes)
                if (!(f >> x) || x > 1000000) x = 0;
            for (std::size_t i = 0; i < likes.size(); ++i) g_likes[i] += likes[i];
        }
        likes = g_likes, write = std::exchange(g_likes_new, false);
    }
    if (write) {
        std::ofstream f(LikesFile(), std::ios::trunc);
        for (const auto x : likes) f << x << ' ';
        if (!f) LOG("[visit] ds2coop-visit-likes.txt could not be saved");
    }
    const bool home = !Visiting() && ready && !cutscene && !worldslot::Busy();
    if (!home) s_home = 0;
    else if (!s_home) s_home = now;
    if (!home || !game::Get().add_likes || now - s_home < 5000 || std::all_of(likes.begin(), likes.end(), [](std::uint64_t x) { return !x; })) return;
    {
        std::lock_guard<std::mutex> l(g_mutex);
        g_likes = {};
    }
    DeleteFileW(LikesFile().c_str());
    const bool ok = AddLikes(likes);
    LOG("[visit] the likes of your visits, given in your own world: %llu %llu %llu %llu %llu%s", likes[0], likes[1], likes[2], likes[3], likes[4],
        ok ? "" : ": FAILED");
    if (ok) feed::Post("The likes of your visit are yours: %llu", likes[0] + likes[1] + likes[2] + likes[3] + likes[4]);
}

}  // namespace

std::string Status() {
    switch (g_state.load()) {
        case State::asking: return "Waiting for the host's world: " + std::to_string(session::WorldPercent()) + " %";
        case State::unpacking:
        case State::ready:
        case State::loading: return "Loading the host's world";
        case State::here: return "You are in the host's world. Your own save is not touched.";
        case State::leaving: return "Leaving the host's world";
        default: return {};
    }
}

void NoteLikes(const std::uint64_t (&likes)[5]) {
    if (g_state.load() != State::here || !session::Active()) return;
    std::lock_guard<std::mutex> l(g_mutex);
    for (std::size_t i = 0; i < 5; ++i)
        if (likes[i] && likes[i] <= 1000000) g_likes[i] += likes[i], g_likes_new = true;
}

bool Visiting() { return g_visiting.load(); }
bool Here() { return g_here.load(); }
bool Apart() { return g_apart.load(); }
void RequestAgain() { g_again = true; }
void RequestTest(Test t) { g_ask = t; }
std::string TestNote() {
    std::lock_guard<std::mutex> l(g_mutex);
    return g_note;
}

void Tick(unsigned long long now, bool ready, bool cutscene) {
    TestTick(ready, cutscene);
    HostTick(now, ready, cutscene);
    LikesTick(now, ready, cutscene);
    Seen s;
    s.now = now;
    // By the role: the player number is gone during a short drop, which must not end the visit.
    s.want = g_testing || (worldslot::Works() && session::Active() && session::GetStatus().role == CoopRole::guest);
    s.linked = g_testing || session::PlayerConnected(0);
    s.host = g_testing ? kTestWorld : session::HostWorld();
    s.copy = g_testing ? kTestWorld : g_copy_world;
    if (std::vector<std::uint8_t> block; g_visit.state == State::asking && session::TakeWorld(&block)) {
        s.block = true;
        auto work = std::make_shared<Work>();
        work->packed = std::move(block);
        g_unpacking = work;
        std::thread([work] {
            work->save = net::UnpackWorld(work->packed, &work->world, &work->error);
            work->done = true;
        }).detach();
    }
    if (g_visit.state == State::unpacking && g_unpacking && g_unpacking->done) {
        const auto work = std::exchange(g_unpacking, nullptr);
        s.unpacked = work->error.empty() ? 1 : -1;
        LOG("[visit] the host's world %08X: %s", work->world, work->error.empty() ? "whole" : work->error.c_str());
        if (s.unpacked > 0) g_copy_world = work->world, g_world = std::make_shared<const Save>(std::move(work->save));
    }
    s.world = ready, s.free = !cutscene, s.busy = worldslot::Busy(), s.title = worldslot::Title();
    const auto loads = worldslot::GetLoads();
    s.began = loads.began, s.failed = loads.failed, s.file = loads.file;
    s.again = g_again.exchange(false) || loads.again;

    const State before = g_visit.state;
    const bool held = g_visit.held;
    switch (g_visit.Step(s)) {
        case Action::none: break;
        case Action::ask:
            worldslot::ClearLoads();
            floor::Reset();
            if (!g_testing) session::SetVisited(kNowhere);
            session::AskWorld(true);
            feed::Post(held ? "The host's world is another one now: it comes again" : "The host's world is on its way");
            break;
        case Action::stop_asking: session::AskWorld(false); break;
        case Action::load:
            if (!g_testing) ownlook::Remember(ready ? game::LocalPlayerEntity() : nullptr);
            if (!held) {  // from their own world
                worldslot::RememberOwn();
                worldslot::KeepInMemory(true);
                g_visiting = true;
                floor::OwnReceipts(false);
            }
            session::SetVisited(kNowhere);
            truckowner::Loads();
            worldslot::Load(g_world);
            break;
        case Action::arrive:
            worldslot::ClearLoads();
            session::SetVisited(g_visit.loaded);
            truckowner::Arrived();
            g_unload = true;
            if (!g_testing) feed::Post("You are in the host's world. Your own save is not touched");
            if (g_testing) Say("2 done: you are in the copy, without its parcels and materials. Save, look around, then press 3");
            break;
        case Action::to_title: worldslot::ToTitle(); break;
        case Action::release:
            worldslot::PutOwnBack();
            worldslot::ClearLoads();
            worldslot::KeepInMemory(false);
            floor::OwnReceipts(true);
            session::SetVisited(0);
            if (g_visit.left) {
                session::AskWorld(false);
                feed::Post("Could not load the host's world. Disconnect and rejoin to retry.");
                LOG("[visit] released the save hold after the last attempt");
            }
            g_visiting = false, g_testing = false;
            break;
        case Action::give_up:
            session::AskWorld(false);
            feed::Post("Could not load the host's world. Disconnect and rejoin to retry.");
            break;
    }
    if (g_visit.state == State::leaving && before != State::leaving) {
        session::AskWorld(false), session::SetVisited(kNowhere);
        if (s.want && s.linked && !g_testing && !g_visit.left) feed::Post("Still joined: the host's world comes back. Disconnect to play in your own");
    }
    if (g_visit.state == State::here || g_visit.state == State::off) g_world.reset();
    if (g_visit.state != State::here) g_unload = false;
    if (g_unload && ready && !cutscene) g_unload = !floor::LeaveCopies(game::LocalPlayerEntity(), now);
    g_here = g_visit.state == State::here && !g_testing && !g_unload && session::PlayerConnected(0) && session::HostWorld() == g_visit.loaded;
    worldslot::RefuseMemory(g_visit.state == State::here && !g_testing && session::PlayerConnected(0));
    // Before the first load too: what the host shares must not go into the player's own world while the copy is on its way.
    // A failed visit must not apply the host's parcels to the guest's own save.
    const bool coming = g_visit.state == State::off && s.want && s.linked;
    g_apart = !g_testing && (coming || (g_visit.state != State::off && g_visit.state != State::here) ||
                             (g_visit.state == State::here && session::PlayerConnected(0) && !g_here));
    if (!g_visit.held) session::SetVisited(g_apart ? kNowhere : 0);
    ownlook::Tick(game::LocalPlayerEntity(), g_visit.state == State::here && !g_testing && ready && !cutscene, now);
    g_state = g_visit.state;
    if (g_visit.state != before) LOG("[visit] %s -> %s", kStates[static_cast<int>(before)], kStates[static_cast<int>(g_visit.state)]);
}

}  // namespace ds2coop::visit
