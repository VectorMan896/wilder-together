#pragma once
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

// A knocked-out player whose game waits for a partner (type 51, relayed; docs/re/rescue-window.md). Only the one who is down sends it, and
// only their game decides: the others show it. [0] 51  [1] phase  [2] helper (0..3, 255 nobody)  [3] seconds left  [4..7] seq u32  [8] percent
namespace ds2coop::net {
inline constexpr std::uint8_t kMsgRescue = 51, kNoHelper = 255;
inline constexpr std::size_t kRescueSize = 9;
enum class RescuePhase : std::uint8_t { over, waiting, helping, up };  // up: that helper got them up
struct Rescue {
    RescuePhase phase = RescuePhase::over;
    std::uint8_t helper = kNoHelper, left_s = 0, percent = 0;
    std::uint32_t seq = 0;
};
inline std::vector<std::uint8_t> EncodeRescue(const Rescue& r) {
    std::vector<std::uint8_t> b(kRescueSize);
    b[0] = kMsgRescue, b[1] = static_cast<std::uint8_t>(r.phase), b[2] = r.helper, b[3] = r.left_s, b[8] = r.percent;
    std::memcpy(&b[4], &r.seq, 4);
    return b;
}
inline bool DecodeRescue(std::span<const std::uint8_t> b, Rescue* out) {
    if (b.size() != kRescueSize || b[0] != kMsgRescue || b[1] > static_cast<std::uint8_t>(RescuePhase::up) || b[3] > 60 || b[8] > 100) return false;
    const auto phase = static_cast<RescuePhase>(b[1]);
    const bool helped = phase == RescuePhase::helping || phase == RescuePhase::up;
    if (helped ? b[2] > 3 : b[2] != kNoHelper) return false;
    *out = {phase, b[2], b[3], b[8], 0};
    std::memcpy(&out->seq, &b[4], 4);
    return true;
}
}  // namespace ds2coop::net
