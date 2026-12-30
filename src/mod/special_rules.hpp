#pragma once
// Which special weapon a gun or a hit belongs to, and whether a MULE one player downed is in the same state here (specials.cpp,
// docs/re/special-weapons.md; the ids are the game's own tables). Without the game, for the tests.
#include <cstdint>

namespace ds2coop::specials {

enum class Weapon : std::uint8_t { none, tranq, bola, maser, rod };
inline constexpr int kWeapons = 5;
inline constexpr const char* CheckId(Weapon w) {
    constexpr const char* ids[kWeapons] = {"", "weapon-tranq", "weapon-bola", "weapon-maser", "weapon-rod"};
    return ids[static_cast<int>(w)];
}
inline constexpr const char* Name(Weapon w) {
    constexpr const char* names[kWeapons] = {"", "tranquilliser", "bola gun", "maser", "electric rod"};
    return names[static_cast<int>(w)];
}
// EDSWeaponId.
inline constexpr Weapon OfGun(std::uint16_t id) {
    if ((id >= 24 && id <= 27) || id == 43) return Weapon::tranq;
    if (id >= 53 && id <= 56) return Weapon::bola;
    if (id == 58 || id == 59) return Weapon::maser;
    if (id == 125 || (id >= 128 && id <= 130)) return Weapon::rod;
    return Weapon::none;
}
// The attack id of a hit (DSDamageInfo +0xA8, 16 bits). The darts' poison goes on as attacks of its own ("Aftermath").
inline constexpr Weapon OfAttack(std::uint16_t id) {
    if (id == 49 || id == 50 || (id >= 54 && id <= 59) || id == 102 || id == 103 || id == 111 || id == 112 || id == 118 || id == 119 || id == 122 ||
        id == 123)
        return Weapon::tranq;
    if (id >= 139 && id <= 143) return Weapon::bola;
    if (id >= 145 && id <= 148) return Weapon::maser;
    if (id >= 356 && id <= 409) return Weapon::rod;
    return Weapon::none;
}

inline constexpr const char* StateName(int state) {  // the defeat types; 4 standing, -1 not loaded here
    constexpr const char* names[] = {"dead", "unconscious", "asleep", "tied up", "standing"};
    return state >= 0 && state <= 4 ? names[state] : "not loaded";
}
enum class Verdict { wait, same, other, unknown };
// `theirs`: the defeat type in the other world. A kill is given here as a faint (enemies.cpp).
inline constexpr Verdict Judge(int theirs, int here, unsigned long long waited_ms) {
    if (here == theirs || (theirs == 0 && here == 1)) return Verdict::same;
    if (waited_ms < 8000) return Verdict::wait;
    return here < 0 ? Verdict::unknown : Verdict::other;
}

// A hit of a bola that flies here only to be seen: not this player's own (its attacker's top byte is 0).
inline constexpr bool CopysBola(std::uint16_t attack, std::uint64_t attacker) { return OfAttack(attack) == Weapon::bola && attacker >> 56 != 0; }

}  // namespace ds2coop::specials
