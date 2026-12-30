#pragma once
// The partner hand-in check (log only; docs/re/shared-orders-design.md, step 4). When you open a terminal's top menu,
// the game builds its hand-in list; that list is logged. Once the menu is closed again, the same builder is run once
// for that terminal with the carrier filter turned around (only the other players' bodies' nodes qualify), the list it
// makes is logged, and it is cleared without handing anything in.
#include <cstdint>
#include <string>
#include <vector>

namespace ds2coop::handinprobe {

// Start-up thread, before hooks::EnableAll. Logged.
void Install();
// Game thread, every frame.
void Tick(std::uint64_t now);

// Your own hand-ins (the Put command, hooked): each piece it handed in, by its order's handle and piece index, with
// the record id and the terminal. Any thread; taken once.
struct HandedIn {
    std::uint64_t handle = 0;
    std::uint16_t index = 0;
    std::uint64_t id = 0;
    std::uint32_t terminal = 0;
};
void TakeHandedIn(std::vector<HandedIn>* out);

// The terminal whose top menu you opened last (0: none yet), and when (GetTickCount64).
std::uint32_t LastTerminal(std::uint64_t* opened_ms);

// Shared order cargo (sharedcargo.cpp): hands in, at `terminal`, the records `ids` that the caller has just put on a
// partner's body (deliver-together-spec.md H0-H5): the builder with only the bodies' nodes as carriers, then only if
// every piece it would hand in (marked here, in a complete or partial entry) is one of `ids`, and there is one at least: the Put command's Do, its Fix and
// the delivered shelf. Game thread, without the manager lock. *why says what happened.
enum class HandIn { done, busy, refused };
// Whether a hand-in would be refused as busy now (spec H0: a menu, pause, result screen, cutscene or loading).
bool HandInBusy();
// What it waits for (null: not busy).
const char* HandInBusyWhy();
// *handed (optional): the records it handed in, when done. `vehicle`: the carrier node of a truck or bike whose cargo counts too, as in
// the game's own terminal menu; the game decides whether it stands near enough. With it, only whole orders: nobody confirmed
// anything here, and the rest of an order may still be on its way.
HandIn HandInFromBodies(std::uint32_t terminal, const std::vector<std::uint64_t>& ids, std::string* why,
                        std::vector<std::uint64_t>* handed = nullptr, void* vehicle = nullptr, bool exact = false);

}  // namespace ds2coop::handinprobe
