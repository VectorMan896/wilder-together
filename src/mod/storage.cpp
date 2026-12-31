#include "mod/storage.hpp"

#include <cstdio>
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <unordered_set>
#include <vector>

#include "mod/cargo.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/posts.hpp"
#include "mod/session.hpp"

namespace ds2coop::storage {
namespace {

// The menu work object (docs/re/cargo-menu.md): set A (Baggage*[], count +0x24070) goes to the slot at +0x24088,
// set B (+0x36098, count +0x48098) to the slot at +0x60; +0x48128 the menu situation. A record's slot is B+0x98,
// a slot's node slot+8, a node's carrier type node+0x10.
constexpr std::size_t kSetA = 0x12070, kCountA = 0x24070, kSetB = 0x36098, kCountB = 0x48098, kSituation = 0x48128;
constexpr std::size_t kRecordSlot = 0x98, kSlotNode = 0x8, kNodeCarrier = 0x10;
constexpr std::uint8_t kCarrierPost = 7, kCarrierStation = 8, kCarrierMulePost = 9;  // EDSBaggageCarrierType Post, Terminal, BanditPost (a MULE post)
constexpr std::uint8_t kCarrierBin = 16;  // the terminal's: what is recycled
constexpr int kMaxLogged = 20;

using CanApplyFn = bool(__fastcall*)(void* ws);
CanApplyFn g_can_apply = nullptr;
std::atomic<int> g_logged{0};

template <class T>
T Rd(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}

// Whether the record sits in a postbox now.
// A postbox, a station or a MULE post: all are kept per world (2026-12-11: host and guest each took the same 4 pieces from
// one MULE post).
bool IsPost(const void* node) {
    const std::uint8_t c = node ? Rd<std::uint8_t>(node, kNodeCarrier) : 0;
    return c == kCarrierPost || c == kCarrierStation || c == kCarrierMulePost;
}

// The record ids (B+0x18) of every piece this player has carried this game run: the player's own cargo.
SRWLOCK g_mine_lock = SRWLOCK_INIT;
std::unordered_set<std::uint64_t> g_mine;  // under g_mine_lock
constexpr std::size_t kRecordId = 0x18, kMineMax = 4096;

bool Mine(const void* b) {
    const std::uint64_t id = Rd<std::uint64_t>(b, kRecordId);
    if (!id || id == ~0ull) return false;
    AcquireSRWLockShared(&g_mine_lock);
    const bool mine = g_mine.count(id) != 0;
    ReleaseSRWLockShared(&g_mine_lock);
    return mine;
}

// In a slot the players share: a MULE post, or a locker of a postbox or station (posts.cpp).
bool InPost(const void* b) { return posts::Shared(Rd<const void*>(b, kRecordSlot)); }

// The number of moving records (both sets) that leave a postbox and are not this player's own; the slot each set goes
// to must not be a postbox's. *own: those that are its own (allowed).
// *bin: some of them go into the terminal's bin.
int TakenFromPost(const char* ws, int player, int* own, bool* bin) {
    int taken = 0;
    const struct { std::size_t list, count, to; } sets[] = {{kSetA, kCountA, 0x24088}, {kSetB, kCountB, 0x60}};
    for (const auto& s : sets) {
        const int n = Rd<int>(ws, s.count);
        if (n <= 0 || n > 0x2000) continue;
        const void* to_slot = Rd<const void*>(ws, s.to);
        const void* to_node = Rd<const void*>(to_slot, kSlotNode);
        void* mgr = nullptr;
        game::ReadMemory(game::Get().baggage_manager, &mgr, sizeof(mgr));
        // Preview destinations include child stacks. Require ancestry back to
        // the local player, never infer ownership from "not a post".
        const auto root = Rd<void*>(mgr, 0x24288);
        const auto other = Rd<void*>(mgr, 0x24290);
        // The take screen moves into copies of your nodes (new addresses, the same ids: 2026-12-19, every guest take
        // was "not under your player nodes", to 669C97FD <- 6565A4FF, your backpack and carrier node ids). A body's
        // nodes have other ids (bit 31 set, bodies_logic.hpp), so the id names yours.
        const std::uint32_t root_id = root ? Rd<std::uint32_t>(root, 0x20) : 0;
        const std::uint32_t other_id = other ? Rd<std::uint32_t>(other, 0x20) : 0;
        const bool to_bin = to_node && Rd<std::uint8_t>(to_node, kNodeCarrier) == kCarrierBin;
        bool to_player = to_bin;  // taken out as well: the host's goes too
        const void* ancestor = to_node;
        for (int depth = 0; ancestor && depth < 8 && !IsPost(ancestor); ++depth) {
            const std::uint32_t id = Rd<std::uint32_t>(ancestor, 0x20);
            if (ancestor == root || ancestor == other || (id && id != 0xFFFFFFFFu && (id == root_id || id == other_id))) {
                to_player = true;
                break;
            }
            ancestor = Rd<const void*>(ancestor, 0x40);
        }
        if (!to_player && player > 0 && to_node) {
            // Why a take is not to you (2026-12-14: every guest take from a MULE post was "destination eligible=0").
            static unsigned logged = 0;
            if (logged < 12) {
                ++logged;
                char chain[200] = {};
                int len = 0;
                const void* a = to_node;
                for (int depth = 0; a && depth < 6 && len < 160; ++depth, a = Rd<const void*>(a, 0x40))
                    len += std::snprintf(chain + len, sizeof(chain) - len, "%s%p id %08X carrier %u%s", depth ? " <- " : "",
                                         a, Rd<std::uint32_t>(a, 0x20), Rd<std::uint8_t>(a, 0x10), IsPost(a) ? " (post)" : "");
                LOG("[storage] move to node %s (set %s): not under your player nodes %p / %p", chain,
                    s.to == 0x60 ? "B" : "A", root, other);
            }
        }
        for (int i = 0; i < n; ++i)
            if (const void* b = Rd<const void*>(ws, s.list + 8 * static_cast<std::size_t>(i)); InPost(b)) {
                const void* slot = Rd<const void*>(b, kRecordSlot);
                // It stays in its locker. From one locker of a box to the other it goes by way of you, as between two boxes.
                if (Rd<void*>(slot, kSlotNode) == to_node && Rd<std::uint8_t>(slot, 0) == Rd<std::uint8_t>(to_slot, 0)) continue;
                const net::PostKey post = posts::KeyOfSlot(slot);
                const bool mine = player > 0 && Mine(b);
                if (to_bin && player > 0) *bin = true, posts::NoteBinned(Rd<std::uint64_t>(b, kRecordId));
                if (!posts::CheckMove(player, post, Rd<std::uint64_t>(b, kRecordId), mine, to_player)) ++taken;
                else if (mine) ++*own;
            }
    }
    return taken;
}

bool __fastcall CanApplyDetour(void* ws) {
    const bool ok = g_can_apply(ws);
    if (!ok || !ws || !session::Active() || !session::PartnerConnected()) return ok;
    const int player = session::MyPlayer();
    if (player < 0) return ok;
    int own = 0;
    bool bin = false;
    int taken = TakenFromPost(static_cast<const char*>(ws), player, &own, &bin);
    if (taken && player > 0) {
        posts::AwaitGrants(1500);
        own = 0;
        taken = TakenFromPost(static_cast<const char*>(ws), player, &own, &bin);
    }
    if (taken && bin) {
        // Never refused: the game then recycles the whole locker, order cargo too (2026-12-31 11:30:45, 41 pieces for the 2 chosen; both orders failed).
        LOG("[storage] %d piece(s) go into the terminal's bin without the host's word", taken);
        return true;
    }
    if (taken == 0) {
        if (own && g_logged.load() < kMaxLogged && g_logged.fetch_add(1) < kMaxLogged)
            LOG("[storage] allowed taking %d piece(s) of your own out of a postbox or MULE post (situation %u)", own,
                Rd<std::uint8_t>(ws, kSituation));
        return true;
    }
    if (g_logged.load() < kMaxLogged && g_logged.fetch_add(1) < kMaxLogged)
        LOG("[storage] blocked %d post piece(s): ownership or destination unverified, or reservation pending", taken);
    return false;
}

unsigned long long g_mine_ms = 0;
std::size_t g_mine_logged = 0;

}  // namespace

bool WasCarried(const void* record) { return Mine(record); }

void Tick(void* local_entity, unsigned long long now_ms) {
    if (!local_entity || now_ms - g_mine_ms < 1000) return;
    g_mine_ms = now_ms;
    std::vector<const char*> recs;
    game::CarriedRecords(local_entity, &recs);
    std::size_t n;
    AcquireSRWLockExclusive(&g_mine_lock);
    for (const char* b : recs) {
        const std::uint64_t id = Rd<std::uint64_t>(b, kRecordId);
        if (id && id != ~0ull && g_mine.size() < kMineMax) g_mine.insert(id);
    }
    n = g_mine.size();
    ReleaseSRWLockExclusive(&g_mine_lock);
    if (n >= g_mine_logged + 25 || (n && !g_mine_logged)) {
        g_mine_logged = n;
        LOG("[storage] %zu piece(s) of your own known (you may take them out of postboxes and MULE posts as a guest)", n);
    }
}

void Install() {
    const auto& a = game::Get();
    if (!a.menu_can_apply_move) {
        LOG("[storage] the move check was not found: guests can take from postboxes");
        return;
    }
    const bool ok = hooks::Create("menu_can_apply_move", a.menu_can_apply_move, &CanApplyDetour, &g_can_apply);
    posts::SetMoveHook(ok);
    LOG("[storage] %s", ok ? "on: shared post withdrawals require a host reservation" : "the hook failed: guests can take from postboxes");
}

}  // namespace ds2coop::storage
