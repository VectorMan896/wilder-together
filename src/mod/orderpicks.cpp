#include "mod/orderpicks.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

#include "mod/constructprobe.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/orderlog.hpp"
#include "mod/post_guard.hpp"
#include "mod/qpid_scope.hpp"
#include "mod/session.hpp"
#include "net/picks.hpp"

namespace ds2coop::orderpicks {
namespace {

constexpr std::size_t kPoolCount = 0x30, kPool = 0x38, kStride = 0x160;  // as floor.cpp
constexpr std::size_t kLink = 0x28, kState = 0x83, kFlags = 0xE8;
constexpr std::uint32_t kPicked = 0x100;  // B+0xE8: told to the missions
constexpr std::uint32_t kPickBaggage = 0x2EE426CE;
// Ids of our messages: slot 0 (bits 41..55; the game looks up without a bounds check) with a number no piece reaches, so
// every lookup of the piece itself finds nothing.
constexpr std::uint64_t kOurId = 0x1FFFFFF0000ull, kOurIdMask = ~0xFFFFull;
constexpr std::size_t kOurIds = 256;

template <class T>
T Rd(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}

// MsgMissionPlayerNotify as 0x122281A builds it.
struct PlayerNotify {
    void* vtable;
    std::uint8_t sent = 0;
    std::uint8_t pad[7]{};
    std::uint16_t flags = 0x101;
    std::uint8_t pad2[6]{};
    std::uint64_t event = kPickBaggage;
    std::uint32_t zero = 0, pad3 = 0;
    std::uint64_t piece = 0;
    std::uint64_t unused = 0;
};
static_assert(sizeof(PlayerNotify) == 0x38 && offsetof(PlayerNotify, event) == 0x18 && offsetof(PlayerNotify, piece) == 0x28);

std::mutex g_mu;  // never held through a call into the game: scripts ask from several threads
net::PickBook g_book;
std::uint64_t g_links[kOurIds] = {};  // the link behind each of our ids
std::uint32_t g_next = 0;
bool g_hooked = false;
std::atomic<bool> g_guest{false};

using AllFn = std::uint8_t(__fastcall*)(std::uint64_t order);
using SomeFn = std::uint8_t(__fastcall*)(std::uint64_t order, std::int32_t n);
AllFn g_all = nullptr;
SomeFn g_some = nullptr;

std::uint8_t __fastcall AllDetour(std::uint64_t order) {
    const std::uint8_t r = g_all(order);
    if (r || !g_guest) return r;
    std::lock_guard<std::mutex> l(g_mu);
    return g_book.All(order & net::kOrderOfLink);
}
std::uint8_t __fastcall SomeDetour(std::uint64_t order, std::int32_t n) {
    const std::uint8_t r = g_some(order, n);
    if (r || !g_guest) return r;
    std::lock_guard<std::mutex> l(g_mu);
    const int have = g_book.Count(order & net::kOrderOfLink);
    return have > 0 && have >= n;
}

// ExtractBaggageInfo(piece, 26 out pointers): the fourth argument gets the order link. The scripts clear the rest first.
#define DS2_EXTRACT_ARGS(X) X(4) X(5) X(6) X(7) X(8) X(9) X(10) X(11) X(12) X(13) X(14) X(15) X(16) X(17) X(18) X(19) X(20) X(21) X(22) X(23) X(24) X(25) X(26)
#define DS2_TYPE(n) , std::uint64_t
#define DS2_PARAM(n) , std::uint64_t a##n
#define DS2_PASS(n) , a##n
using ExtractFn = std::uint64_t(__fastcall*)(std::uint64_t, void*, void*, std::uint64_t* DS2_EXTRACT_ARGS(DS2_TYPE));
ExtractFn g_extract = nullptr;
std::uint64_t __fastcall ExtractDetour(std::uint64_t piece, void* a1, void* a2, std::uint64_t* link DS2_EXTRACT_ARGS(DS2_PARAM)) {
    if ((piece & kOurIdMask) != kOurId) return g_extract(piece, a1, a2, link DS2_EXTRACT_ARGS(DS2_PASS));
    std::lock_guard<std::mutex> l(g_mu);
    if (link) *link = g_links[piece % kOurIds];
    return 0;
}

std::uint64_t IdFor(std::uint64_t link) {
    std::lock_guard<std::mutex> l(g_mu);
    const std::uint32_t i = g_next++ % kOurIds;
    g_links[i] = link;
    return kOurId | i;
}
bool Tell(void* missions, std::uint64_t id) {
    PlayerNotify m{game::Get().player_notify_vtable};
    m.piece = id;
    __try {
        reinterpret_cast<void(__fastcall*)(void*, void*, std::int32_t)>(game::Get().mission_tell)(missions, &m, 0);  // the kind (0x2EE426CE) here makes 0x139DAC0 drop a piece that is not there
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::uint8_t AskAll(std::uint64_t order) {
    __try {
        return g_all(order);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

void SendHost(void* mgr) {
    static std::vector<net::Pick> s_last;
    std::vector<net::Pick> picks;
    const char* pool = Rd<const char*>(mgr, kPool);
    const auto n = Rd<std::int32_t>(mgr, kPoolCount);
    for (std::int32_t i = 0; pool && i < n && i < 0x7FFF && picks.size() < net::kPicksMax; ++i) {
        const char* b = pool + std::size_t(i) * kStride;
        const auto link = Rd<std::uint64_t>(b, kLink);
        if (!link || posts::PerSaveOrder(link) || !(Rd<std::uint32_t>(b, kFlags) & kPicked)) continue;
        const auto state = Rd<std::uint8_t>(b, kState);
        const std::uint64_t order = link & net::kOrderOfLink;
        if (state == 0 || state == 3 || !orderlog::Taken(order)) continue;
        if (std::none_of(picks.begin(), picks.end(), [&](const net::Pick& p) { return p.link == link; }))
            picks.push_back({link, AskAll(order) != 0});
    }
    std::sort(picks.begin(), picks.end(), [](const net::Pick& a, const net::Pick& b) { return a.link < b.link; });
    if (picks != s_last) {
        for (const net::Pick& p : picks)
            if (std::find(s_last.begin(), s_last.end(), p) == s_last.end())
                LOG("[picks] order piece %016llX was picked up in your world%s: the guests' orders are told",
                    static_cast<unsigned long long>(p.link), p.all ? ", the last one its order asks for" : "");
        s_last = picks;
    }
    session::SetHostPicks(picks);
}

void TellGuest() {
    std::vector<net::Pick> in;
    if (session::TakeHostPicks(&in)) {
        std::lock_guard<std::mutex> l(g_mu);
        g_book.Set(std::move(in));
    }
    void* missions = constructprobe::Missions();
    if (!missions) return;
    // Without the lock: only this thread changes the book, and Taken asks the game.
    for (const std::uint64_t link : g_book.Due([](std::uint64_t order) { return orderlog::Taken(order); })) {
        const bool all = g_book.All(link & net::kOrderOfLink);
        const bool ok = Tell(missions, IdFor(link));
        LOG("[picks] your order is told that piece %016llX was picked up%s%s", static_cast<unsigned long long>(link),
            all ? ", the last one it asks for" : "", ok ? "" : ": the game FAULTED");
    }
}

}  // namespace

bool HostHas(std::uint64_t link) {
    std::lock_guard<std::mutex> l(g_mu);
    return g_guest && g_book.Has(link);
}

void Install() {
    const auto& a = game::Get();
    g_hooked = a.order_all_picked && a.order_some_picked && a.baggage_extract && a.player_notify_vtable && a.mission_tell &&
               hooks::Create("order_all_picked", reinterpret_cast<AllFn>(a.order_all_picked), &AllDetour, &g_all) &&
               hooks::Create("order_some_picked", reinterpret_cast<SomeFn>(a.order_some_picked), &SomeDetour, &g_some) &&
               hooks::Create("baggage_extract", reinterpret_cast<ExtractFn>(a.baggage_extract), &ExtractDetour, &g_extract);
    LOG("[picks] order cargo picked up by one player %s", g_hooked ? "moves every player's To-Do on" : "does NOT move the others' To-Do (no hook)");
}

void Tick(unsigned long long now_ms, const void* entity) {
    static qpid::AreaScope scope;
    static unsigned long long next = 0;
    const int player = session::MyPlayer();
    const bool active = g_hooked && entity && session::Active() && (player == 0 || (player > 0 && session::PlayerConnected(0)));
    const auto gs = active ? game::ReadGameState() : game::GameState{};
    void* mgr = nullptr;
    if (active && !gs.loading) game::ReadMemory(game::Get().baggage_manager, &mgr, 8);
    if (scope.Change({player, player > 0 ? session::FloorConnection() : 0u, mgr, entity, session::World()})) {
        g_guest = scope.Ready() && player > 0;
        std::lock_guard<std::mutex> l(g_mu);
        g_book.Clear();
        session::SetHostPicks({});
        std::vector<net::Pick> old;
        session::TakeHostPicks(&old);
        next = now_ms + 3000;  // the orders of a world just loaded
    }
    if (!scope.Ready() || gs.cutscene || now_ms < next) return;
    next = now_ms + 500;
    if (player == 0) SendHost(mgr);
    else TellGuest();
}

}  // namespace ds2coop::orderpicks
