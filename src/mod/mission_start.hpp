#pragma once

#include <cstdint>

namespace ds2coop::orders {
constexpr std::uint32_t kCargoMade = 0x40000u;

// RequestStartMission returns its decision in AL. On rejection the upper
// register bits may still contain a pointer or an earlier result.
constexpr bool StartAccepted(std::uint64_t result) {
    return static_cast<std::uint8_t>(result) != 0;
}

// Only undo our temporary cargo suppression on the original available order.
constexpr bool CanUndoSuppression(std::uint64_t expected, std::uint64_t current, std::uint16_t state,
                                  std::uint32_t before, std::uint32_t after) {
    return expected && expected == current && state == 0xA && !(before & kCargoMade) &&
           after == (before | kCargoMade);
}
}  // namespace ds2coop::orders
