#pragma once
// What the game's dialog tells each player once, the first time they walk around with a build that has another text
// (notice.cpp). Change it with each build: short, in plain words. The game's text tags work: <color name=orange>.
namespace ds2coop {
inline constexpr char kNews[] =
    "<color name=orange>Wilder Together</color>\n"
    "\n"
    "New in this build:\n"
    "- One floor for all: cargo only a guest's game had is put aside while the host is within 500 m\n"
    "- The host's lost cargo shows its destination in a guest's cargo menu\n"
    "- When a player draws a cased gun, the others see the case break too\n"
    "- <color name=orange>Powers on F</color> while you wear the character, on foot:\n"
    "  Fragile jumps to where you look, F again takes her back\n"
    "  Tomorrow goes under and moves unseen for up to 20 s, F brings her up\n"
    "  Rainy brings rain and mends her cases for 10 s, then rests 60 s\n"
    "- Settings, Character: pick another key for the power\n"
    "- Materials paid into roads and the monorail count for everyone\n"
    "- Fragile's and Tomorrow's hair goes under a hat or raised hood, on all their looks\n"
    "- Characters' hands meet when Sam's do, as when he rubs them in the cold\n"
    "- More blue lights take your suit colour: BB pod, backpack and exoskeleton\n"
    "- Sam's rain hood on other characters, and the Odradek at rest in its player's suit colour\n"
    "- Fragile's jump and Tomorrow's dive have the game's own sounds and effects\n"
    "- Tomorrow's tar pool stays on the ground, follows her while she is under, and her steps are silent there\n"
    "- Rainy's rain falls at once, within 80 m of her\n"
    "- Tomorrow, Fragile and Higgs always sense BTs within 150 m, outlined in red\n"
    "- Rainy's rain mends the cases of players beside her: no setting needed\n"
    "- Sam's boots are offered only on the three looks they fit\n"
    "\n"
    "Known issues:\n"
    "- The materials kept in a station are still each player's own\n"
    "\n"
    "To turn this message off, open the co-op menu.";
}  // namespace ds2coop
