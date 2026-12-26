#include "net/savedpicks.hpp"

#include <algorithm>

namespace ds2coop::net {

namespace {
void Put16(std::vector<std::uint8_t>& o, std::uint16_t v) {
    o.push_back(static_cast<std::uint8_t>(v)), o.push_back(static_cast<std::uint8_t>(v >> 8));
}
void Put32(std::vector<std::uint8_t>& o, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) o.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
}
std::uint16_t Get16(std::span<const std::uint8_t> in, std::size_t at) {
    return static_cast<std::uint16_t>(in[at] | in[at + 1] << 8);
}
std::uint32_t Get32(std::span<const std::uint8_t> in, std::size_t at) {
    std::uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= std::uint32_t{in[at + i]} << (8 * i);
    return v;
}
}  // namespace

std::vector<std::vector<std::uint8_t>> EncodeSavedPicks(std::uint8_t list, const std::vector<std::uint32_t>& ids) {
    std::vector<std::uint32_t> clean;
    for (std::uint32_t id : ids)
        if (id) clean.push_back(id);
    std::vector<std::vector<std::uint8_t>> out;
    if (clean.empty() || list > 1) return out;
    const std::size_t parts = std::min(kSavedPartsMax, (clean.size() + kSavedPerPart - 1) / kSavedPerPart);
    for (std::size_t part = 0; part < parts; ++part) {
        const std::size_t first = part * kSavedPerPart, n = std::min(kSavedPerPart, clean.size() - first);
        std::vector<std::uint8_t> o = {kMsgSavedPicks, list};
        Put16(o, static_cast<std::uint16_t>(part)), Put16(o, static_cast<std::uint16_t>(parts));
        Put16(o, static_cast<std::uint16_t>(n));
        for (std::size_t i = 0; i < n; ++i) Put32(o, clean[first + i]);
        out.push_back(std::move(o));
    }
    return out;
}

bool DecodeSavedPicks(std::span<const std::uint8_t> in, SavedPicks* out) {
    if (in.size() < kSavedHeader || in[0] != kMsgSavedPicks || in[1] > 1) return false;
    SavedPicks s;
    s.list = in[1], s.part = Get16(in, 2), s.parts = Get16(in, 4);
    const std::size_t n = Get16(in, 6);
    if (!s.parts || s.parts > kSavedPartsMax || s.part >= s.parts || !n || n > kSavedPerPart) return false;
    if (in.size() != kSavedHeader + 4 * n) return false;
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint32_t id = Get32(in, kSavedHeader + 4 * i);
        if (!id) return false;
        s.ids.push_back(id);
    }
    *out = std::move(s);
    return true;
}

void SavedSet::Add(std::span<const std::uint32_t> ids) {
    if (ids.empty()) return;
    ids_.insert(ids_.end(), ids.begin(), ids.end());
    std::sort(ids_.begin(), ids_.end());
    ids_.erase(std::unique(ids_.begin(), ids_.end()), ids_.end());
}

bool SavedSet::Contains(std::uint32_t id) const { return std::binary_search(ids_.begin(), ids_.end(), id); }

}  // namespace ds2coop::net
