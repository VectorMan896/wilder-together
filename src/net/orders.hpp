#pragma once
// Order notices (docs/link-protocol.md type 12). When a player's game starts or
// completes a mission, it tells the others which one (its handle, stable across saves for missions from game data, and
// its resource's ObjectUUID); each other game logs what it has of the same mission. Sent by every player, relayed by
// the host. One notice per message, 36 bytes:
//   [0] 12  [1] what (1 accepted, 2 completed, 3 to 7 below)  [2..3] the sender's mission state u16 (what 1 reserves bit 15 for terminal acceptance)  [4..7] event u32 (the sender's
//   counter, random start)  [8..15] handle u64  [16..31] the resource's ObjectUUID
//   [32..35] world u32: the host's world it was told in (net/roster.hpp); one of another world is not used
// A story order's finish is shared, so that its cutscene plays for everyone at once (#99): 3 mine is about to finish and
// waits (state 1: handed in at a terminal, its cutscene waits until you are near), 4 ready (state 1: I do not have it in
// progress, do not wait for me), 5 finish it now (state 1: it was handed in at a terminal), 6 the
// hand-in's cutscene starts here: uuid = the key of the terminal's sequence network, state = the cutscene's node in it.
// 7: the terminal's script put the story on its step `state` as an order was taken here; uuid = that step's, handle = the story's own mission.
// Each notice is sent kOrderSends times, kOrderRepeatMs apart; the receiver handles each event number once.
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace ds2coop::net {

inline constexpr std::uint8_t kMsgOrders = 12;
inline constexpr std::size_t kOrderSize = 36;
inline constexpr unsigned kOrderSends = 3;
inline constexpr std::uint64_t kOrderRepeatMs = 1000;
inline constexpr std::uint8_t kOrderAsk = 3, kOrderReady = 4, kOrderGo = 5, kOrderScene = 6, kOrderStep = 7;

struct OrderNotice {
    std::uint8_t what = 0;  // 1 accepted, 2 completed, kOrderAsk, kOrderReady, kOrderGo, kOrderScene, kOrderStep
    std::uint16_t state = 0;
    std::uint32_t event = 0;
    std::uint64_t handle = 0;
    std::uint8_t uuid[16] = {};
    std::uint32_t world = 0;
};

std::vector<std::uint8_t> EncodeOrder(const OrderNotice& n);
bool DecodeOrder(std::span<const std::uint8_t> in, OrderNotice* out);

}  // namespace ds2coop::net
