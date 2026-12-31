#pragma once
// The MULE hit template on disk (enemies.cpp): a partner's knock-out is replayed here as a copy of a real damage
// record of this game, and a game had none until it knocked out a MULE itself (test 2026-12-13 20:51: "no damage
// record kept"). The first one is kept in the ds2coop folder for every later run and for a second copy on this PC. Heap
// addresses are cleared before it is written; the game build's timestamp is in the header, so a game update starts
// over.
#include <cstdint>
#include "net/enemies.hpp"
#include <cstring>
#include <span>
#include <vector>

namespace ds2coop::enemies {

inline constexpr std::uint32_t kHitMagic = 0x484D5344u;  // "DSMH"
inline constexpr std::uint32_t kHitVersion = 1;

inline std::vector<std::uint8_t> EncodeHit(std::span<const std::uint8_t> info, std::uint32_t build) {
    std::vector<std::uint8_t> out(12 + info.size());
    const std::uint32_t head[3] = {kHitMagic, kHitVersion, build};
    std::memcpy(out.data(), head, 12);
    std::memcpy(out.data() + 12, info.data(), info.size());
    return out;
}

inline bool DecodeHit(std::span<const std::uint8_t> file, std::uint32_t build, std::span<std::uint8_t> info) {
    if (file.size() != 12 + info.size()) return false;
    std::uint32_t head[3];
    std::memcpy(head, file.data(), 12);
    if (head[0] != kHitMagic || head[1] != kHitVersion || head[2] != build || !build) return false;
    std::memcpy(info.data(), file.data() + 12, info.size());
    return true;
}

// Every 8-byte field that looks like a heap address (user range, aligned, outside the game's image) set to 0: the
// game null-checks them (2026-12-11 21:04: a copied record still pointing at a gone bullet crashed the defeat).
inline int ClearHeapAddresses(std::span<std::uint8_t> info, std::uint64_t image, std::uint64_t image_size) {
    int cleared = 0;
    for (std::size_t off = 0; off + 8 <= info.size(); off += 8) {
        std::uint64_t v;
        std::memcpy(&v, info.data() + off, 8);
        const bool in_image = v >= image && v < image + image_size;
        if (v >= 0x100000000ull && v < 0x800000000000ull && !(v & 7) && !in_image) {
            std::memset(info.data() + off, 0, 8);
            ++cleared;
        }
    }
    return cleared;
}

// Retransmissions and retries share the original deadline.
inline constexpr auto kPendingMs = net::kKnockoutMs;
inline constexpr unsigned long long kRetryMs = 100;
inline bool PendingAlive(unsigned long long since, unsigned long long now) {
    return now >= since && now - since < kPendingMs;
}

}  // namespace ds2coop::enemies
