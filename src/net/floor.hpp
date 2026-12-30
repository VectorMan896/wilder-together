#pragma once
// Shared floor cargo (docs/re/floor-cargo-spec.md, docs/link-protocol.md types 7 and 8).
//
// Type 7, the ground (host -> guest): the host's shareable floor pieces near the guest, sent as one or more chunks
// of the same snapshot, plus the answers to the guest's claims (in chunk 0 only).
//   [0] 7  [1] zero  [2..5] snapshot seq u32  [6] chunk u8  [7] chunks u8 (1..kGroundMaxChunks)
//   [8..19] center f32[3] (the guest position the host used)  [20..23] radius f32  [24] result count u8
//   [25] entry count u8; then results (13 bytes: req u32, result u8, host id u64), then entries (167 bytes: host id
//   u64, name u32, flags u8, guest key u32, link u64, position f64[3], rotation f32[9], case f32, contents f32, amount f32,
//   then the saved state: has block u8 (0/1), +0x90 u32, +0x94..+0x96 u8[3], the +0xD0 block's first 0x1E bytes, then the dropper name zero-padded to 32 bytes)
// Type 8, the claims (guest -> host): every open claim, repeated every kClaimRepeatMs until answered.
//   [0] 8  [1] zero  [2..5] seq u32  [6] count u8  [7] zero; then claims (93 bytes: op u8, req u32, host id u64,
//   guest key u32, name u32, position f64[3], rotation f32[9], case f32, contents f32, amount f32, saved state)
// Request numbers start at a random value per connection, so answers from an earlier session never match.
#include <cstddef>
#include <cstdint>
#include <span>
#include "net/name.hpp"
#include <vector>

namespace ds2coop::net {

inline constexpr std::uint8_t kMsgGround = 7;
inline constexpr std::uint8_t kMsgFloorClaims = 8;
inline constexpr std::size_t kSavedState = 38;  // FloorPlace's saved state on the wire
inline constexpr std::size_t kGroundHeader = 26, kGroundResult = 13, kGroundEntry = 101 + kSavedState + kNameMax;
inline constexpr std::size_t kGroundResultsMax = 8, kGroundEntriesPerChunk = 5, kGroundMaxChunks = 32;
inline constexpr std::size_t kGroundMax = kGroundEntriesPerChunk * kGroundMaxChunks;  // 160 pieces
inline constexpr std::size_t kClaimHeader = 8, kClaimSize = 97 + kSavedState, kClaimsMax = 8;
static_assert(kGroundHeader + kGroundResultsMax * kGroundResult + kGroundEntriesPerChunk * kGroundEntry <= 1099);
static_assert(kClaimHeader + kClaimsMax * kClaimSize <= 1099);
static_assert(kGroundMaxChunks <= 32);  // GroundAssembler keeps a bit per chunk
inline constexpr std::uint64_t kGroundMinMs = 100, kGroundRepeatMs = 1000, kClaimRepeatMs = 250;

// Entry flags.
inline constexpr std::uint8_t kGroundMission = 1;      // the host's record belongs to a mission (B+0x28)
inline constexpr std::uint8_t kGroundHeldByGuest = 2;  // the guest carries it (stashed on the host)
inline constexpr std::uint8_t kGroundGuestPlaced = 4;  // the guest owns its position (it dropped it)
inline constexpr std::uint8_t kGroundFromGuest = 8;    // made for a guest's new drop: guest_key is valid
// Who put the piece down last (its owner, shown on its label): bit 4 set, the player (0 the host, 1..3 a guest) in
// bits 5-6. Bit 4 clear: nobody in this session (a piece of the world), bits 5-6 zero.
inline constexpr std::uint8_t kGroundHasOwner = 16;
inline constexpr std::uint8_t kGroundStored = 0x80;  // held for the guest in a MULE post
// kGroundStored without kGroundHeldByGuest: the piece is on the bed of the host's truck. Its place is the truck's, told anew when that
// stands or went 20 m on.
inline constexpr bool GroundOnBed(std::uint8_t flags) { return (flags & (kGroundStored | kGroundHeldByGuest)) == kGroundStored; }
inline constexpr std::uint8_t kGroundBike = kGroundFromGuest;  // on a bed: a bike's, not a truck's
inline constexpr std::uint8_t kGroundFlags = 0xFF;
inline constexpr std::uint8_t GroundOwnerFlags(int player) {
    return player < 0 || player > 3 ? 0 : static_cast<std::uint8_t>(kGroundHasOwner | player << 5);
}
inline constexpr int GroundOwner(std::uint8_t flags) { return flags & kGroundHasOwner ? (flags >> 5) & 3 : -1; }

// wear (protocol 15): the guest's game changed a lying piece's case or contents (a shot, a fall, the repair spray):
// the claim's case / contents are the new absolute values, written onto the host's record.
enum class ClaimOp : std::uint8_t { take = 1, drop = 2, settle = 3, new_drop = 4, gone = 5, wear = 6, store = 7, deliver = 8, load = 9 };
// load: the guest put the piece it holds on the bed of the truck (a bike: terminal 1) that stands at the claim's place.
// delivered: no claim's answer (req 0): the host's game handed in its piece from this guest's body (protocol 40).
enum class ClaimResult : std::uint8_t { ok = 0, refused = 1, stale = 2, delivered = 3 };

struct FloorPlace {
    double pos[3] = {};
    float rot[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};  // the record's 3x3, as the game stores it
    float case_life = 0, contents_life = 0, amount = 0;
    // The rest of what the game's save writer (0x1178570) keeps per record, so a piece that crosses the floor keeps
    // its state (2026-12-11: a drained repair spray came back with 150 uses; case/contents/amount do not hold them).
    // Not the +0xDC timer (the record's own clock) nor pointers and carry flags.
    static constexpr std::size_t kBlock = 0x1E;  // the save writer reads bytes 0..0x1D of the +0xD0 block
    bool has_block = false;
    std::uint32_t v90 = 0;
    std::uint8_t v94[3] = {};
    std::uint8_t block[kBlock] = {};  // zero when !has_block
};

struct GroundEntry {
    std::uint64_t host_id = 0;
    std::uint32_t name = 0;
    std::uint8_t flags = 0;
    // Mission only: the host's current pickup receipt (zero when absent).
    std::uint32_t guest_key = 0;
    // A mission piece's order link (B+0x28, with its piece index), 0 for any other. Story and standard order handles
    // are the same in every save, so the guest can link its copy to its own copy of the order (protocol 17).
    std::uint64_t link = 0;
    // A lost parcel only: the station it goes to (the construction id, the same in every game), 0 if not known. Its link is no use
    // to a guest: the number is per save (protocol 57).
    std::uint32_t dest = 0;
    FloorPlace place;
    std::string dropper;  // frozen at drop, empty for own or unattributed cargo
};

struct GroundResult {
    std::uint32_t req = 0;
    ClaimResult result = ClaimResult::ok;
    std::uint64_t host_id = 0;
};

struct Ground {
    std::uint32_t seq = 0;
    float center[3] = {};
    float radius = 0;
    std::vector<GroundResult> results;  // at most kGroundResultsMax
    std::vector<GroundEntry> entries;   // at most kGroundMax
    // Same pieces in the same places and the same answers (positions within 1 cm, lives within 0.5 %): nothing new
    // to send.
    bool SameAs(const Ground& o) const;
};

struct FloorClaim {
    ClaimOp op = ClaimOp::take;
    std::uint32_t req = 0;
    std::uint64_t host_id = 0;  // new_drop: the piece's order link (0: in no order)
    std::uint32_t guest_key = 0;
    std::uint32_t name = 0;
    FloorPlace place;
    // GONE: the terminal the guest handed the piece in at (0: not a hand-in), so the host's game hands in its own
    // piece there too (protocol 18).
    // DELIVER (protocol 40): the terminal the guest opened while it holds the host's order pieces that its own game
    // cannot hand in; the host's game hands in there what that guest carries. A piece on the bed of the host's truck
    // or bike: what lies on that one too.
    // TAKE uses the same spare word for a mission ticket. Bit 31
    // requests recovery of that exact ticket instead of a new pickup.
    std::uint32_t terminal = 0;
};

struct FloorClaims {
    std::uint32_t seq = 0;
    std::vector<FloorClaim> claims;  // at most kClaimsMax
};

// The snapshot as chunks, each one packet. Entries past kGroundMax and results past kGroundResultsMax are left out.
std::vector<std::vector<std::uint8_t>> EncodeGround(const Ground& g);
// Puts a snapshot back together from its chunks. Feed every type-7 message; Take returns a whole snapshot newer
// than the last one taken. A chunk of an older snapshot than the one being gathered is dropped; a newer one starts
// over.
class GroundAssembler {
public:
    // False for a malformed chunk (wrong size, a count past its maximum, a bad flag, padding, a value not finite).
    bool Add(std::span<const std::uint8_t> chunk);
    bool Take(Ground* out);
    void Reset();

private:
    bool gathering_ = false, have_taken_ = false, ready_ = false;
    std::uint32_t seq_ = 0, taken_seq_ = 0;
    std::uint8_t chunks_ = 0;
    std::uint32_t got_ = 0;  // bit per chunk
    Ground building_, done_;
};

std::vector<std::uint8_t> EncodeFloorClaims(const FloorClaims& c);  // claims past kClaimsMax are left out
bool DecodeFloorClaims(std::span<const std::uint8_t> in, FloorClaims* out);

}  // namespace ds2coop::net
