#pragma once
// Melee moves in the animation values (public #29, docs/re/melee.md): the rules, as plain logic with no game code, so the
// tests can check them. Every move is started by the same inputs, which the pose + anim stream and the pulses carry.
#include <cstddef>
#include <cstdint>

namespace ds2coop::melee {

// Indices in the player's animation table: the move is held on, its kind and variant, and the pulse that starts it.
inline constexpr std::size_t kIsTackle = 165, kRewind = 206, kKind = 392, kVariant = 393;

inline constexpr const char* KindName(float kind) {
    constexpr const char* names[] = {"cargo punch",  "combo", "kick",          "Tar hunter swing", "tackle", "?",
                                     "melee weapon", "glove combo", "glove charge", "counter",  "martial arts",
                                     "shake off",    "lariat"};
    return kind >= 0 && kind < 13 ? names[static_cast<int>(kind)] : "?";
}

// Kinds whose tag is known by its name; the others count as missed only once you played them with a tag yourself.
inline constexpr bool HasTag(float kind) { return kind == 1 || kind == 2 || kind == 4; }

// One per character: true in the frame a move starts. The next hit of a combo starts while the last one is still held.
class Starts {
public:
    bool Step(bool held, bool rewind) {
        const bool start = held && (!held_ || (rewind && !rewind_));
        held_ = held, rewind_ = rewind;
        return start;
    }

private:
    bool held_ = false, rewind_ = false;
};

// The tags a move raises on the graph that plays it: slots of DSPlayerEntity's tag id table (entity+0x378).
struct Tag {
    std::uint32_t slot;
    const char* name;
};
inline constexpr Tag kTags[] = {
    {24, "Tackle"},          {25, "Kick"},           {26, "RiderKick"},       {99, "Weapon_Fire_Melee"},
    {100, "Weapon_Fire_Melee_Throw"}, {101, "Weapon_Fire_Melee_DirectAttack"},
    {108, "AttackCombo1"},   {109, "AttackCombo2"},  {110, "AttackCombo3"},   {111, "AttackCombo4"},
    {112, "AttackCombo5"},   {114, "RodAttackCombo"}, {115, "BoomerangAttackCombo"}, {116, "MeleeWeapon_AttackCombo"},
    {198, "ComboPunchRight"}, {199, "ComboPunchLeft"}, {200, "ComboKickRight"}, {201, "ComboKickLeft"},
    {230, "Baggage_Throw"},
};

}  // namespace ds2coop::melee
