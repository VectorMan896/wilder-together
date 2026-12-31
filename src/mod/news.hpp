#pragma once
// What the game's dialog tells each player once, the first time they walk around with a build that has another text
// (notice.cpp). Change it with each build: short, in plain words. The game's text tags work: <color name=orange>.
namespace ds2coop {
inline constexpr char kNews[] =
    "<color name=orange>Wilder Together: a test build</color>\n"
    "\n"
    "Much of this is new and barely tested. Cargo can vanish or double, a mission can fail or get stuck, and the game can crash.\n"
    "<color name=orange>Your save can be damaged: play on a spare one.</color> Your saves are copied into ds2coop-backups before a session. Keep a copy of your own too\n"
    "Story co-op is tested up to the fourth order only.\n"
    "\n"
    "New in this build:\n"
    "- A guest who recycles from a private locker recycles only what they picked. Before, everything in it could go\n"
    "- Crafted vehicles stay their maker's, also after a load, and show for the others soon after they are made\n"
    "- Story orders: cargo you put down stays for the others, both get the private room, and the next order starts for all\n"
    "- Riding along: steadier seats, wheels on the ground, and it works on a controller\n"
    "- A BT killed by one player is gone for the others\n"
    "- F1 lists all controls\n"
    "- The mod's files are in one folder now, ds2coop. Your settings move there by themselves\n"
    "\n"
    "New and hardly tested: private lockers, truck cargo, mines, hot springs, animals, Watchers, mechs, fast travel together, the party jukebox, cargo presets, warnings of slides, floods and fires\n"
    "\n"
    "Something broke? Send us the logs of both players, and say who was the host.\n"
    "\n"
    "To turn this message off, open the co-op menu.";
}  // namespace ds2coop
