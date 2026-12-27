#pragma once
// One large block from the host to one guest, complete and in order, over the link's datagrams, which may get lost, come twice
// or in another order. For the host's world when a guest visits it (docs/re/join-leave.md). Pure logic, no sockets.
// Message type 42, never relayed. Little endian:
//   ask   g->h: 42, 1                                              repeated until the block comes
//   part  h->g: 42, 2, id u32, size u32 (the whole block), index u16, up to kBulkPart bytes
//   got   g->h: 42, 3, id u32, next u16 (all before it are here), 32 bytes: a bit for each of the 256 parts from `next` on
// The sender keeps at most a window of parts on the way: it grows while they arrive and halves when one is lost.
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace ds2coop::net {

inline constexpr std::uint8_t kMsgBulk = 42;
inline constexpr std::size_t kBulkHead = 12, kBulkPart = 1088, kBulkGot = 40, kBulkMax = 20 << 20;
inline constexpr std::uint64_t kBulkAskMs = 1000;
inline constexpr std::size_t kBulkBurst = 32;  // parts at most in one Take

using Block = std::vector<std::uint8_t>;

std::vector<std::uint8_t> BulkAsk();
bool IsBulkAsk(std::span<const std::uint8_t> in);

class BulkSend {
public:
    BulkSend(std::uint32_t id, std::shared_ptr<const Block> block);  // 1..kBulkMax bytes
    // What to send now; call it every few ms.
    std::vector<std::vector<std::uint8_t>> Take(std::uint64_t now);
    void OnGot(std::span<const std::uint8_t> in, std::uint64_t now);
    bool Done() const { return base_ == parts_.size(); }

private:
    struct Part {
        std::uint64_t sent = 0;  // when last, 0: never
        bool got = false, again = false;
    };
    void Got(std::size_t i, std::uint64_t now);
    std::uint32_t id_;
    std::shared_ptr<const Block> block_;
    std::vector<Part> parts_;
    std::size_t base_ = 0, next_ = 0, on_way_ = 0;  // all before base_ arrived; next_: the first never sent
    double window_ = 32, round_ms_ = 100;
    std::uint64_t slowed_ = 0;
};

class BulkReceive {
public:
    // False: not a valid part. A part of another block starts over with that one.
    bool OnPart(std::span<const std::uint8_t> in, std::uint64_t now);
    std::optional<std::vector<std::uint8_t>> Take(std::uint64_t now);  // what to tell the sender, when it is due
    bool Receiving(std::uint64_t now) const { return !got_.empty() && !Complete() && now - last_ < 5000; }
    bool Complete() const { return !got_.empty() && next_ == got_.size(); }
    int Percent() const { return got_.empty() ? 0 : static_cast<int>(have_ * 100 / got_.size()); }
    // The block, once.
    std::optional<Block> TakeBlock();

private:
    std::uint32_t id_ = 0;
    Block block_;
    std::vector<bool> got_;
    std::size_t next_ = 0, have_ = 0;
    unsigned news_ = 0;
    bool taken_ = false;
    std::uint64_t last_ = 0, told_ = 0;
};

}  // namespace ds2coop::net
