#pragma once
// The worn-parts message (docs/link-protocol.md, type 16; issue #36): the parts hanging on a player that the partner's
// copy may lack (cap, glasses or mask, gloves, the Strand's belt piece...), each by its resource's GUID, so the
// receiver can make the same part on the copy, pin it where the sender's is and show it when the sender's shows.
// One set is split into chunks that each fit a relayed packet:
//
//   [0] message type (16)  [1] chunk index  [2] chunk count (1..8)  [3] parts in this chunk  [4..7] set sequence u32
//   then per part: flags u8 (bit 0 visible, bit 1 pinned: hangs on a helper of the player, bit 2 a second helper
//   (customized mover), bit 3 an offset matrix, bit 4 the glove's glow, bit 5 alone: the character worn,
//   bit 6 a hat's or glasses' look), GUID 16 bytes, then only with their flag:
//   helper 16 bytes (pinned), second helper 16 bytes, offset 16 f32 (finite), glow 48 bytes, look 5 bytes
//
// A set has at most kMaxWornParts parts. Sent when it changes (at most kWornMinMs apart) and again every
// kWornRepeatMs; the receiver keeps the newest complete set (WornAssembler).
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace ds2coop::net {

inline constexpr std::uint8_t kMsgWorn = 16;
inline constexpr std::size_t kWornHeader = 8;
inline constexpr std::size_t kMaxWornParts = 24;
inline constexpr std::size_t kMaxWornChunks = 8;
inline constexpr std::uint64_t kWornMinMs = 100;
inline constexpr std::uint64_t kWornRepeatMs = 1000;

// Optional companion to type 16. Complete snapshot in one relay packet, no part creation.
inline constexpr std::uint8_t kMsgMeshes = 36;
inline constexpr std::size_t kMaxMeshModels = 24;
struct MeshModel {
    std::array<std::uint8_t, 16> art{};
    bool root = false;
    // 0 skips a foreign controller. Otherwise bit 2 marks ownership, bits 0/1 visibility/shadow.
    std::vector<std::uint8_t> switches;
    bool operator==(const MeshModel&) const = default;
    bool SameModel(const MeshModel& other) const {
        return root == other.root && art == other.art && switches.size() == other.switches.size();
    }
};
using MeshSet = std::vector<MeshModel>;
std::vector<std::uint8_t> EncodeMeshes(const MeshSet& set, std::uint32_t seq);
bool DecodeMeshes(std::span<const std::uint8_t> in, MeshSet* out, std::uint32_t* seq);

// Which hat or glasses a part is, and its colours: most hats share one resource (docs/re/worn-looks.md). Item ids are EDSItemId.
struct ItemLook {
    std::uint8_t item = 0;     // a hat or glasses
    std::uint8_t colour = 0;   // 0..31: the palette's number, 30 gold, 31 silver
    std::uint8_t turned = 0;   // a hat worn backwards (0 or 1)
    std::uint8_t lens = 0;     // the glasses' lens colour, 0..4
    std::uint8_t glasses = 0;  // with a hat: the glasses worn too (0 none): some hats look different with them
    bool operator==(const ItemLook&) const = default;
    static bool Hat(std::uint8_t id);
    static bool Glasses(std::uint8_t id);
    bool Valid() const;
};

struct WornPart {
    enum Flags : std::uint8_t { kVisible = 1, kPinned = 2, kHelper2 = 4, kOffset = 8, kGlow = 16, kCharacter = 32, kLook = 64 };
    std::uint8_t flags = 0;
    std::array<std::uint8_t, 16> guid{};
    std::array<std::uint8_t, 16> helper{};   // kPinned
    std::array<std::uint8_t, 16> helper2{};  // kHelper2
    std::array<float, 16> offset{};          // kOffset
    std::array<std::uint8_t, 48> glow{};     // kGlow
    ItemLook look{};                         // kLook
    std::uint8_t pieces = 0;                 // kCharacter: which of Sam's things stay on it (castload::Piece)
    std::size_t Size() const;                // its encoded size
    bool SameAs(const WornPart& o) const;    // fields without their flag are not compared
    // A piece of cargo in a hand, not a worn part: where it hangs. Its "GUID" is the slot type (8 right hand, 9 left),
    // the piece's number in that slot, then zeros (no resource has such a GUID).
    static std::array<std::uint8_t, 16> HeldId(std::uint8_t slot, std::uint8_t n) { return {slot, n}; }
    // Not a part: the character the player wears over their own body (#58). Its GUID is the character's resource.
    bool Character() const { return flags == kCharacter; }
    bool Held() const { return (guid[0] == 8 || guid[0] == 9) && guid == HeldId(guid[0], guid[1]); }
};

struct Worn {
    std::uint32_t seq = 0;
    std::vector<WornPart> parts;
    // A completed set replaces the previous outfit, including an empty set.
    std::array<std::uint8_t, 16> CharacterKey() const {
        const WornPart* found = nullptr;
        for (const auto& part : parts) {
            if (!part.Character()) continue;
            if (found) return {};
            found = &part;
        }
        return found ? found->guid : std::array<std::uint8_t, 16>{};
    }
    bool SameAs(const Worn& o) const;  // the parts, in order, without the sequence number
};

// The set as chunks of at most `max_size` bytes each (at least one, even for no parts). Parts past kMaxWornParts, or
// past kMaxWornChunks chunks, are left out.
std::vector<std::vector<std::uint8_t>> EncodeWorn(const Worn& w, std::size_t max_size);

struct WornChunk {
    std::uint8_t index = 0, count = 0;
    std::uint32_t seq = 0;
    std::vector<WornPart> parts;
};
// False for a malformed chunk: wrong type or size, index not below the count, a count of 0 or over kMaxWornChunks,
// unknown flags, a look that is not Valid, a second helper or offset without the pin, an offset that is not finite.
bool DecodeWornChunk(std::span<const std::uint8_t> in, WornChunk* out);

// Puts a set back together from its chunks. Chunks of an older set than the newest complete one are ignored; a newer
// set's first chunk drops the one being gathered.
class WornAssembler {
public:
    // True when `c` completed a set: *out is that set.
    bool Add(const WornChunk& c, Worn* out);
    void Reset() { *this = WornAssembler{}; }

private:
    bool have_done_ = false, gathering_ = false;
    std::uint32_t done_seq_ = 0, seq_ = 0;
    std::uint8_t count_ = 0;
    std::uint32_t got_ = 0;  // bit per chunk index
    std::vector<WornPart> chunks_[kMaxWornChunks];
};

}  // namespace ds2coop::net
