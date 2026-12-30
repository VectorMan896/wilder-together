#pragma once
// Rules for ghost mechs that need no game (docs/re/mech-sync.md).
#include <array>
#include <cstdint>
#include <string_view>
#include <vector>

namespace ds2coop::enemies {
// A ghost mech's damage component, by its class: DSGhostMechDamageComponent and the four classes made from it. The game destroys all
// of these the same way.
constexpr bool IsMechDamage(std::string_view cls) {
    for (const std::string_view kind : {"DSGhostMech", "DSMechSoldier", "DSDeng", "DSBdog", "DSBikeRb"})
        if (const auto at = cls.find(kind); at != cls.npos && cls.substr(at + kind.size()).starts_with("DamageComponent")) return true;
    return false;
}
// A mech a partner destroyed, waiting until it is loaded here. Partners report camps up to 1 km away; on foot (2.2 m/s in the logs)
// that is 7.5 minutes. Not kept much longer: a camp may get new mechs with the same names.
constexpr unsigned long long kMechWaitMs = 10 * 60 * 1000;
struct WaitingMech {
    std::array<std::uint8_t, 16> uuid{};
    int player = -1;
    std::uint32_t event = 0;
    unsigned long long since = 0;
};
constexpr bool MechWaitOver(const WaitingMech& w, unsigned long long now) { return now >= w.since && now - w.since >= kMechWaitMs; }
// One entry a mech; a later report of the same one starts its time again.
inline void WaitForMech(std::vector<WaitingMech>& list, const WaitingMech& w) {
    for (WaitingMech& x : list)
        if (x.uuid == w.uuid) {
            x = w;
            return;
        }
    if (list.size() < 64) list.push_back(w);
}
// Whether a mech follows its runner's world: 1 after 5 s within 2 m of its place there while that place moved 5 m, -1 after 10 s further
// off than that, else 0.
class FollowCheck {
public:
    int Add(double off, double moved, double dt) {
        walked_ += moved;
        if (off <= 2) near_ += dt, far_ = 0;
        else far_ += dt, near_ = walked_ = 0;
        return near_ >= 5 && walked_ >= 5 ? 1 : far_ >= 10 ? -1 : 0;
    }

private:
    double near_ = 0, far_ = 0, walked_ = 0;
};
}  // namespace ds2coop::enemies
