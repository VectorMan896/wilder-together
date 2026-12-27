#include "net/bulk.hpp"

#include <algorithm>
#include <cstring>

namespace ds2coop::net {
namespace {
enum Sub : std::uint8_t { kAsk = 1, kPart, kGot };
constexpr std::size_t kBits = 256;
constexpr double kMinWindow = 8, kMaxWindow = 512;
std::size_t Parts(std::size_t size) { return (size + kBulkPart - 1) / kBulkPart; }
}  // namespace

static_assert(kBulkMax / kBulkPart + 1 < 0xFFFF);

std::vector<std::uint8_t> BulkAsk() { return {kMsgBulk, kAsk}; }
bool IsBulkAsk(std::span<const std::uint8_t> in) { return in.size() == 2 && in[0] == kMsgBulk && in[1] == kAsk; }

BulkSend::BulkSend(std::uint32_t id, std::shared_ptr<const Block> block)
    : id_(id), block_(std::move(block)), parts_(Parts(block_->size())) {}

std::vector<std::vector<std::uint8_t>> BulkSend::Take(std::uint64_t now) {
    std::vector<std::vector<std::uint8_t>> out;
    const auto send = [&](std::size_t i) {
        const std::size_t at = i * kBulkPart, n = std::min(kBulkPart, block_->size() - at);
        std::vector<std::uint8_t> m(kBulkHead + n);
        const auto size = static_cast<std::uint32_t>(block_->size());
        const auto index = static_cast<std::uint16_t>(i);
        m[0] = kMsgBulk, m[1] = kPart;
        std::memcpy(&m[2], &id_, 4);
        std::memcpy(&m[6], &size, 4);
        std::memcpy(&m[10], &index, 2);
        std::memcpy(&m[kBulkHead], block_->data() + at, n);
        parts_[i].again = parts_[i].sent != 0;
        parts_[i].sent = now ? now : 1;
        out.push_back(std::move(m));
    };
    const auto late = static_cast<std::uint64_t>(std::clamp(2 * round_ms_ + 60, 150.0, 2000.0));
    for (std::size_t i = base_; i < next_ && out.size() < kBulkBurst; ++i) {
        if (parts_[i].got || now - parts_[i].sent < late) continue;
        if (now - slowed_ >= late) window_ = std::max(kMinWindow, window_ / 2), slowed_ = now;  // once per loss, not per part
        send(i);
    }
    while (next_ < parts_.size() && on_way_ < static_cast<std::size_t>(window_) && next_ - base_ < kBits && out.size() < kBulkBurst)
        send(next_++), ++on_way_;
    return out;
}

void BulkSend::Got(std::size_t i, std::uint64_t now) {
    Part& p = parts_[i];
    if (p.got || !p.sent) return;
    p.got = true, --on_way_;
    if (!p.again) round_ms_ += (static_cast<double>(now - p.sent) - round_ms_) / 8;
    window_ = std::min(kMaxWindow, window_ + (slowed_ ? 8 / window_ : 1));  // doubles each round trip until the first loss
}

void BulkSend::OnGot(std::span<const std::uint8_t> in, std::uint64_t now) {
    if (in.size() != kBulkGot || in[0] != kMsgBulk || in[1] != kGot || std::memcmp(&in[2], &id_, 4)) return;
    std::uint16_t next = 0;
    std::memcpy(&next, &in[6], 2);
    if (next > next_) return;  // never sent
    for (std::size_t i = base_; i < next; ++i) Got(i, now);
    for (std::size_t b = 0; b < kBits && next + b < next_; ++b)
        if (in[8 + b / 8] >> (b % 8) & 1) Got(next + b, now);
    while (base_ < parts_.size() && parts_[base_].got) ++base_;
}

bool BulkReceive::OnPart(std::span<const std::uint8_t> in, std::uint64_t now) {
    if (in.size() <= kBulkHead || in[0] != kMsgBulk || in[1] != kPart) return false;
    std::uint32_t id = 0, size = 0;
    std::uint16_t index = 0;
    std::memcpy(&id, &in[2], 4);
    std::memcpy(&size, &in[6], 4);
    std::memcpy(&index, &in[10], 2);
    if (!size || size > kBulkMax || index >= Parts(size)) return false;
    const std::size_t at = index * kBulkPart, n = std::min<std::size_t>(kBulkPart, size - at);
    if (in.size() != kBulkHead + n) return false;
    if (got_.empty() || id != id_) {
        *this = {};
        id_ = id, block_.resize(size), got_.resize(Parts(size));
    } else if (Parts(size) != got_.size() || (!taken_ && size != block_.size())) {
        return false;
    }
    last_ = now, ++news_;  // also one that came again: the sender did not hear of it
    if (got_[index]) return true;
    std::memcpy(block_.data() + at, in.data() + kBulkHead, n);
    got_[index] = true, ++have_;
    while (next_ < got_.size() && got_[next_]) ++next_;
    return true;
}

std::optional<std::vector<std::uint8_t>> BulkReceive::Take(std::uint64_t now) {
    if (!news_ || (news_ < 16 && now - told_ < 20 && !Complete())) return std::nullopt;
    news_ = 0, told_ = now;
    std::vector<std::uint8_t> m(kBulkGot);
    const auto next = static_cast<std::uint16_t>(next_);
    m[0] = kMsgBulk, m[1] = kGot;
    std::memcpy(&m[2], &id_, 4);
    std::memcpy(&m[6], &next, 2);
    for (std::size_t b = 0; b < kBits && next_ + b < got_.size(); ++b)
        if (got_[next_ + b]) m[8 + b / 8] |= static_cast<std::uint8_t>(1u << (b % 8));
    return m;
}

std::optional<Block> BulkReceive::TakeBlock() {
    if (!Complete() || taken_) return std::nullopt;
    taken_ = true;
    return std::move(block_);
}

}  // namespace ds2coop::net
