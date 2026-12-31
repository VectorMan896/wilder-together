#pragma once
// The orders logger (log only; docs/re/orders-logger.md): what each order is, and what the other players' games have
// of it, for the shared-orders work (one player takes an order, every player's game starts the same one).
//   - A mission started in this game: its handle (stable across saves when bit 28 is clear: copied from game data),
//     its resource (class, ObjectUUID, name), its state, time limits and cargo list; 2 s and 12 s later its cargo
//     records (where each piece went: terminal shelf, backpack, ground...) and its running timers.
//   - Sent to the other players (net/orders.hpp); each other game logs its own instance of the same mission (found by
//     handle, else by ObjectUUID): its state there, or that it has none.
//   - A mission completed; the likes a delivery gives per category; this game's porter levels and ranks (the
//     DSPlayRecordManager's records), at the start and after each delivery.
#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "net/worldtable.hpp"

namespace ds2coop::orderlog {

// Start-up thread, before hooks::EnableAll: the completion and likes hooks (call-through).
void Install();
// The game thread (ReservedStartMission Do / RequestStartMission): a mission this game starts. `share`: tell the other
// players (false for a guest's order the host-takes-orders rule refuses). The same handle twice within 30 s: once.
void NoteStarted(std::uint64_t handle, const char* how, bool share, bool terminal = false);
// The title scene already has a player and a writable mission table (#93).
// ReadGameState includes WaitOnTitle, Setup and pending load transitions in loading.
constexpr bool WorldReady(bool player, bool known, bool loading) {
    return player && known && !loading;
}
constexpr bool CanSync(bool world_ready, bool cutscene, std::uint64_t lo) {
    constexpr auto paused = (1ull << 30) | (1ull << 2);  // SystemPause, PauseMenu
    return world_ready && !cutscene && !(lo & paused);
}
// A guest's own copy of a story order the host finished.
enum class HostDone {
    drop,    // not in progress here any more
    wait,    // the guest can finish it: it has its cargo, or the order needs none from a terminal (walk somewhere)
    finish,  // only the host had the cargo: finished here too
};
constexpr HostDone AfterHostDone(unsigned state, int terminal_pieces, int records_here) {
    if (state != 0x14) return HostDone::drop;
    return terminal_pieces > 0 && records_here == 0 ? HostDone::finish : HostDone::wait;
}
// Whether the host's next story order may start here now: not over another story order still in progress (its ending
// scenes would be skipped, 2026-12-20 00:28: the guest stood in the new order's terminal scene, 1.1 km from it), and
// only out of menus and some time after the last scene (`quiet_ms`): longer when one was finished here lately, since its scenes
// come in a row with gaps and the last of them may start the next order itself. A menu does not start that time again: with
// one opened every half minute the order never started (2026-12-27 13:21 and 13:33).
constexpr bool MayStartNext(bool other_in_progress, std::uint64_t free_ms, std::uint64_t quiet_ms, bool finished_lately, bool confirmed_terminal = false) {
    return !other_in_progress && free_ms >= 3000 && quiet_ms >= (finished_lately && !confirmed_terminal ? 60000u : 5000u);
}
// Whether this game follows another player who started a story order: only one never started here. A finished one is
// "available" again with flags 0x8000006 (2026-12-24 02:22:45: "Return Home" was started a second time), a new one has 0 or 4.
// A guest too: the host began a new game for a moment, and its "Return Home" waited in the guest's game for seven minutes,
// then started there with that order's suit and BB pod, the guest's own gear gone (2026-12-27 03:25:45).
constexpr bool FollowsStart(unsigned state, std::uint32_t flags) { return state == 0xA && !(flags & 0x8040002); }
// How long ago, for a time that another thread, or this one a moment later, may have noted after `now` was read: 0, not 584
// million years (2026-12-27 13:19:27: a cutscene was refused in the instant it was announced, "not ready within 25 s").
constexpr std::uint64_t Age(std::uint64_t now, std::uint64_t since) { return now > since ? now - since : 0; }
// A story order's finish is shared (#99): the others finish theirs too. Story orders only, with a handle that is the same in
// every save (bit 28 clear), in progress here.
constexpr bool SharesFinish(std::uint64_t handle, unsigned state) {
    return state == 0x14 && ((handle >> 32) & 0x3F) == 1 && !(handle & 0x10000000);
}
// Bits per player. A player in a menu, a scene or a loading screen is waited for, but never for long.
constexpr bool MayFinish(unsigned others, unsigned ready, std::uint64_t held_ms) {
    return (others & ~ready) == 0 || held_ms >= 20000;
}
// The game's state bits BossBattle, AfterBeatBoss, AfterBeatBossForTimer (enemies.cpp).
constexpr bool InBossFight(std::uint64_t lo) { return (lo & (1ull << 16 | 1ull << 17 | 1ull << 56)) != 0; }
// Whether an order another player finished may be finished here now. Not in a boss fight: this game's own script finishes it
// and shows its result. One a script finished there: this game's own script gets 20 s to do the same first.
constexpr bool MayFinishFor(bool terminal, bool boss, std::uint64_t ms) { return !boss && (terminal || ms >= 20000); }
// One that a compiled script of the game finished there (a "go" with kByScript): 15 of those 17 scripts also set story facts, resume the
// scenes that wait for them or move the ship, and a finish we ask for does none of it (docs/re/party-vote.md, T19). So after the 20 s
// this game's own stays open, for its own script to finish; FollowHostStory finishes it only when its only cargo is gone.
// Whether it is left to the hand-in repeated here with this game's own copy of the cargo (sharedcargo.cpp), which comes some 0.2 s after the "go".
// Finished without it, the results page counted no cargo: a C, and nothing in the career statistics (2026-12-30).
constexpr bool LeftToHandIn(bool terminal, bool has_copy, std::uint64_t since_go_ms) { return terminal && has_copy && since_go_ms < 2500; }
// The same for an order whose cargo every game has linked (orders::LinkedDelivery): the hand-in here waits for a menu or a record that is still made.
// `can`: this game has records of it and nothing refused them. After that it is finished all the same: left open it blocks every story order after it,
// and the page takes the other player's result anyway (score.cpp).
constexpr bool WaitsForLinked(bool can, std::uint64_t since_go_ms) { return since_go_ms < (can ? 10000u : 2500u); }
inline constexpr std::uint32_t kByScript = 2;
constexpr bool LeavesOpen(bool script, std::uint64_t ms) { return script && ms >= 20000; }
// The story's own step that goes with an order: order 0028 (40) and step 10040, 0032 (50) and 10050 (every run of 2026-12-30). Only the game that
// took the order at the terminal is put on it, and only a game on it gets the private room after the delivery. The first three orders' steps
// begin in every game by themselves.
constexpr bool StepOfOrder(std::int64_t step, std::uint64_t order) {
    const auto n = static_cast<std::int64_t>(order & 0xFFFF);
    return ((order >> 32) & 0x3F) == 1 && n >= 40 && n < 1000 && step >= 10000 && step <= 65535 && step % 1000 == n;
}
// What ends when step `to` begins: the ones before it in the same chapter (10030 for 10040), and their parts (10030010).
constexpr std::int64_t MainStep(std::int64_t step) { return step >= 10000000 ? step / 1000 : step; }
constexpr bool EndsBefore(std::int64_t step, std::int64_t to) { return MainStep(step) / 10000 == to / 10000 && MainStep(step) < to; }
constexpr bool IsPast(std::int64_t step, std::int64_t to) { return MainStep(step) / 10000 == to / 10000 && MainStep(step) > to; }
// Whether another player's start at a terminal is followed soon after a scene (MayStartNext): from the third order on. The first two are
// started by the first delivery's scenes.
constexpr bool StartsSoon(std::uint64_t handle) { return ((handle >> 32) & 0x3F) == 1 && (handle & 0xFFFF) > 0x14; }
// The second order. A script starts it at the end of the first one's scenes and opens the route tutorial.
inline constexpr std::uint64_t kSecondOrder = 0x0000010100000014;
// "Return Home", the first order: a script finishes it as a player walks in, and the finish starts the story's long scene. Held until
// the others are near and free, as before 0549e42 (281 ms to 1.2 s, 2026-12-24 and 12-26: the scene played for all); no page follows
// it, unlike a boss order. Who is not near then keeps the order and gets the scene by walking in (public #66).
inline constexpr std::uint64_t kReturnHome = 0x000001010000000A;
constexpr bool HoldsFinish(std::uint64_t handle, bool terminal) { return handle == kReturnHome && !terminal; }
// Whether a player joins the cutscene of another's hand-in: only near who handed it in (the owner, 2026-12-23: nobody is
// moved there from far away). -1 = the distance is not known.
constexpr double kJoinMetres = 50;
constexpr bool JoinsScene(double metres) { return metres >= 0 && metres <= kJoinMetres; }
// This player's likes and porter level per category (delivery, battle, stealth, service, bridge link), from their save.
// False while they are not there, or changed while being read.
bool ReadPorter(std::array<std::uint64_t, 5>* likes, std::array<std::uint8_t, 5>* levels);
// Game thread: how far this player is from another one, or -1.
double MetresFrom(int player);
// Whether the others are told to finish an order handed in here at a terminal, and its cutscene starts: once all of them are
// near and ready, at most 60 s (the owner, 2026-12-23), then without them. `scene`: a cutscene waits. Without one within
// 2 s the hand-in has none, and nobody has to come. Bits per player.
constexpr bool MayStartScene(unsigned others, unsigned there, unsigned ready, bool scene, std::uint64_t ms) {
    if (scene) return (others & ~there) == 0 || ms >= 60000;
    return ms >= 2000 && MayFinish(others, ready, ms);
}
// Whether the others are asked once more: one who joined or loaded a world since then never heard it, and was waited for in vain.
constexpr bool AsksAgain(unsigned others, unsigned ready, std::uint64_t asked_ms) { return (others & ~ready) != 0 && asked_ms >= 5000; }
// Any thread: true while the cutscene of an order handed in here waits for the others. HoldScene also notes that there is
// one; call it only for the network whose next node is a cutscene.
// Any thread: the first order's long scene is held for the others (party.cpp): first-scene counts from its start.
void NoteSceneWaits();
bool SceneMayWait();
bool HoldScene();
// Any thread: a cutscene starts here, node `node` (-1: not found) of the sequence network `network`. The first one after a
// story order is handed in here is told to the others, with what it goes on to. `instance`: that network. True for that one.
bool NoteCutscene(const std::array<std::uint8_t, 16>& network, int node, const void* instance);
// Game thread: this game's orders for the comparison with the host's world (worldcheck.cpp): those in progress, and the story orders that
// are done. Never one numbered per save. Correct: brings this game's order to the host's; false: there is no way to.
std::vector<net::TableRow> Orders();
std::vector<net::TableRow> LostDestinations();
bool Correct(const net::TableDiff& d, std::uint64_t now);
// `ready`: CanSync. `world`: WorldReady.
void Tick(std::uint64_t now, bool ready, bool world);
// The host, when a guest connects (any thread): on the next Tick, every order the host has in progress is told to the
// players again, so a guest who joined after the host took an order starts it too (the 2026-12-13 late join: the guest
// never heard of the host's Main Order 3, took it itself and got 2 more pieces).
void ResendActive(bool copied = false);  // copied: a guest got a copy of this world, and what was finished since counts too
// Whether the mission with this handle is taken in this game: in progress (0x14), or accepted with its cargo made
// (flag 0x40000) while it still reads available.
bool Taken(std::uint64_t handle);
// Whether your save's story is at this order or past it.
bool StoryReached(std::uint64_t handle);
inline constexpr std::uint64_t kLinkMask = 0xE00FFFFFFFFFFFFFull;  // a cargo piece's link without its piece index (bits 52..60)
// Game thread: the order a cargo piece's link names, for the log. The name is in the game's language, and may be empty.
struct OrderFacts {
    std::string name, type, state;
};
OrderFacts About(std::uint64_t link);
// The station (construction id) your lost cargo order goes to; 0: no such order, or not a lost cargo one.
std::uint32_t LostDestination(std::uint64_t link);

}  // namespace ds2coop::orderlog
