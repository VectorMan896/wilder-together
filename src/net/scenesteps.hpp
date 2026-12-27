#pragma once
// What a hand-in's cutscene goes on to (docs/link-protocol.md type 33, docs/re/party-vote.md, #99). DS2's sequence
// networks call each other like subroutines: the terminal's networks wait at a node while the cutscene's network runs,
// and go on to the grading page, a room or the next scene after it. Sent with the cutscene's own notice (type 12,
// what 6), so that the others' networks wait for it at the same nodes. Sent by every player, relayed by the host:
//   [0] 33  [1] part (0..parts-1)  [2] parts (1..)  [3] callers in this part  [4..7] id u32 (the sender's, one per
//   cutscene)  [8..15] the order's handle u64  [16] areas in this part
//   then 18 bytes per caller (the cutscene's own first): its network's key, the node it waits at u16
//   then 4 bytes per network area the sender's game connected since the terminal was opened: its id u32
//   then 51 bytes per fact: kind u8 (1 bool, 2 int, 3 enum), flags u8 (bit 2: set while the order finished), context u8 (facts.cpp), key, value, initial value
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace ds2coop::net {

inline constexpr std::uint8_t kMsgSceneSteps = 33;
inline constexpr std::size_t kSceneHeader = 17, kSceneCaller = 18, kSceneFact = 51;
inline constexpr std::size_t kMaxSceneCallers = 8, kMaxSceneAreas = 5, kSceneFactsPerPart = 18, kMaxSceneParts = 8;
inline constexpr std::uint16_t kMaxSceneNode = 1024;
inline constexpr std::uint8_t kSceneContexts = 3;

struct SceneCaller {
    std::uint8_t network[16] = {};
    std::uint16_t node = 0;
};
inline constexpr std::uint8_t kFactOfFinish = 4;  // SceneFact::flags
struct SceneFact {
    std::uint8_t kind = 0, flags = 0, context = 0;
    std::uint8_t key[16] = {}, value[16] = {}, initial[16] = {};
};
struct SceneSteps {
    std::uint32_t id = 0;
    std::uint64_t handle = 0;
    std::vector<SceneCaller> callers;
    std::vector<std::uint32_t> areas;
    std::vector<SceneFact> facts;  // in the order they were set
};

// Always at least one part, also with nothing in it: the others wait for it. What does not fit is left out.
std::vector<std::vector<std::uint8_t>> EncodeSceneSteps(const SceneSteps& s);

// Puts one player's parts together; a part can come more than once and in any order.
class SceneStepsIn {
public:
    // False for a malformed part.
    bool Add(std::span<const std::uint8_t> in);
    // The steps of that order's cutscene, once all their parts are here.
    bool Take(std::uint64_t handle, SceneSteps* out);

private:
    std::uint32_t id_ = 0;
    std::uint64_t handle_ = 0;
    std::vector<SceneSteps> parts_;
    std::vector<bool> have_;
};

}  // namespace ds2coop::net
