#pragma once
// The pose message: one player's position and facing, sent inside a link "app" payload (docs/link-protocol.md).
//
//   [0] message type (1 = pose)  [1] flags (bit 0 has a character, bit 1 in a cutscene)  [2] player  [3] zero  [4..7] sequence u32  [8..31] position 3 x f64
//   [32..67] rotation 9 x f32 (three column vectors: right, forward, up)  [68..69] game area u16 (EDSArea)
//   [70..93] with flag bit 3 (sits in a vehicle), else zero: where on it, 3 x i16 in mm and 9 x i16 (rotation x 32767)   all little-endian, 94 bytes
//
// The sender numbers poses in sending order; the receiver keeps only the newest (packets can arrive out of order).
// `player` says whose pose it is (0 = the host, 1 = the guest; more guests later, when the host relays).
// Type 2 (pose + anim) is the same 94 bytes followed by an animation block (src/net/anim.hpp).
#include <cstddef>
#include <cstdint>
#include <span>

namespace ds2coop::net {

inline constexpr std::uint8_t kMsgPose = 1;
inline constexpr std::uint8_t kMsgPoseAnim = 2;
inline constexpr std::size_t kPoseSize = 94;

// The game's own map numbers (EDSArea): each continent is a map of its own, with coordinates of its own.
inline constexpr std::uint16_t kAreaUnknown = 0xFFFF, kAreaMexico = 100, kAreaAustralia = 200;
inline constexpr const char* AreaName(std::uint16_t area) {
    return area == kAreaMexico ? "Mexico" : area == kAreaAustralia ? "Australia" : area == kAreaUnknown ? "an unknown map" : "another map";
}
inline constexpr bool OtherMap(std::uint16_t a, std::uint16_t b) { return a != b && a != kAreaUnknown && b != kAreaUnknown; }

// A place on a vehicle, in its own axes (right, forward, up): metres, and the three columns.
struct Seat {
    float at[3] = {};
    float rot[9] = {};
};

struct Pose {
    enum Flags : std::uint8_t {
        kHasEntity = 1,   // clear while the player has no character (loading)
        kInCutscene = 2,  // the player's game is playing a cutscene: its character goes wherever the scene puts it
        kElsewhere = 4,   // set here on receipt, never sent: they are on another map, so kHasEntity is off (their place means nothing here)
        kSeated = 8,      // they sit in a vehicle: `seat` is where on it
    };
    std::uint8_t flags = 0;
    std::uint8_t player = 0;
    std::uint32_t seq = 0;
    double pos[3] = {};
    float rot[9] = {};
    std::uint16_t area = kAreaUnknown;
    Seat seat;
};

// `type`: kMsgPose, or kMsgPoseAnim when an animation block follows.
void EncodePose(const Pose& pose, std::uint8_t out[kPoseSize], std::uint8_t type = kMsgPose);
// False for a malformed message: wrong size or type, or a value that is not finite or is out of the world. For a
// pose + anim message, *anim gets the bytes after the pose (empty for a plain pose); the caller decodes them.
bool DecodePose(std::span<const std::uint8_t> in, Pose* out, std::span<const std::uint8_t>* anim = nullptr);
// True if `seq` is newer than `last` (sequence numbers wrap around).
inline bool PoseNewer(std::uint32_t seq, std::uint32_t last) { return static_cast<std::int32_t>(seq - last) > 0; }

}  // namespace ds2coop::net
