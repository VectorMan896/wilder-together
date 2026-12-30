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
    "- The first four story orders: everyone has the order's cargo, its markers and the same grade\n"
    "- The first long scene starts for all together\n"
    "- A partner's truck is heard, and its lights, boost and riders' guns show\n"
    "- A partner's backpack shows all its attachments, also on the ground\n"
    "- Thrown holograms show for everyone\n"
    "- After a load, a guest stands beside the host\n"
    "\n"
    "New and hardly tested: private lockers, truck cargo, mines, hot springs, animals, Watchers, mechs, fast travel together, the party jukebox, cargo presets, warnings of slides, floods and fires\n"
    "\n"
    "Something broke? Send us the logs of both players, and say who was the host.\n"
    "With thanks to Osiyossmusic, author of <color name=orange>Sam's Dooms</color>: nexusmods.com/deathstranding2onthebeach/mods/123\n"
    "\n"
    "To turn this message off, open the co-op menu.";
}  // namespace ds2coop
