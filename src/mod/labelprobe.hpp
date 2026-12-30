#pragma once
// A guest's copies of the host's order cargo show their order's data in the cargo menu (always on; "ShownAsOrderCargo"),
// and the label probe (log only; docs/HANDOFF.md "Porter names"): which game code shows a player's name on cargo or over
// things in the world, and what a cargo record carries when it does. Five pass-through hooks (each calls the game's
// own function, reads and logs, with caps so a session's log stays small):
//   - the user-name table lookup 0x1467950 (every UI that shows a player name calls it): caller and user id;
//   - the cargo porter-name source 0x1473960 (record B): the record's id, name, order handle and flags;
//   - the cargo detail panel 0x154C8C0: the selected row's record and its porter-name flag (B+0xE8 bit 17);
//   - the menu text builder 0x155BF20 (the other caller of 0x1473960): its arguments' classes;
//   - DSUIHoloName3DHUDLogic's update (vtable slot 10, 0x1681610): the floating holo names, their parts and owners.

#include <cstdint>

namespace ds2coop::labelprobe {

// Which logo the game's lists give cargo of the order with this number (0x156B980); 0: none, the plain one.
inline constexpr std::uint8_t OrderIconKind(std::uint64_t order) {
    const auto kind = static_cast<std::uint8_t>((order >> 32) & 0x3F);
    if (!(order & 0x1FFFFFFF) || !kind) return 0;
    if (kind == 6 || kind == 9 || kind == 10 || (kind >= 13 && kind <= 16)) return 9;
    return kind == 7 && ((order >> 45) & 1) ? 10 : kind;
}

// Start-up thread, before hooks::EnableAll. `on` is the ini's label_probe (false: only the menu's two). Logs which hooks are on.
void Install(bool on);

}  // namespace ds2coop::labelprobe
