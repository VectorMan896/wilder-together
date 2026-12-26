#pragma once
// The host's saved pick-ups (issue #85; docs/re/world-pickups-spec.md section 11), host -> each guest at connect:
// the ids in the host save's permanent list (the collectible manager's +0x77818: crystals that do not regrow and
// similar) and its group ring (+0x7770C: picked cryptobiote clusters). A guest who reaches an area first then does not
// find there what the host took in earlier sessions. Direct, not relayed (each guest gets the host's own lists).
//   [0] 27  [1] list (0 ids, 1 group ids)  [2..3] part u16  [4..5] parts u16 (1..kSavedPartsMax)  [6..7] count u16
//   (0..kSavedPerPart)  then count ids u32 (never 0)
// The link loses packets: every part is sent kSavedRounds times; parts are idempotent (the guest merges them).
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace ds2coop::net {

inline constexpr std::uint8_t kMsgSavedPicks = 27;
inline constexpr std::size_t kSavedHeader = 8, kSavedPerPart = 256, kSavedPartsMax = 64;  // at most 16384 ids a list
inline constexpr int kSavedRounds = 3;
inline constexpr std::uint64_t kSavedPartMs = 100;  // one part per 100 ms

struct SavedPicks {
    std::uint8_t list = 0;  // 0 ids, 1 group ids
    std::uint16_t part = 0, parts = 1;
    std::vector<std::uint32_t> ids;  // at most kSavedPerPart
};

// One list in parts (none for an empty list; ids of 0 left out; more than kSavedPartsMax parts cut).
std::vector<std::vector<std::uint8_t>> EncodeSavedPicks(std::uint8_t list, const std::vector<std::uint32_t>& ids);
bool DecodeSavedPicks(std::span<const std::uint8_t> in, SavedPicks* out);

// The guest's copy: sorted, no repeats.
class SavedSet {
public:
    void Add(std::span<const std::uint32_t> ids);
    bool Contains(std::uint32_t id) const;
    std::size_t size() const { return ids_.size(); }
    const std::vector<std::uint32_t>& Ids() const { return ids_; }
    void Clear() { ids_.clear(); }

private:
    std::vector<std::uint32_t> ids_;
};

}  // namespace ds2coop::net
