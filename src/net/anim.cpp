#include "net/anim.hpp"

#include <cmath>
#include <cstring>

namespace ds2coop::net {

namespace {

constexpr std::size_t kHeader = 8;

bool Same(std::uint8_t type, const std::array<float, 4>& a, const std::array<float, 4>& b) {
    return std::memcmp(a.data(), b.data(), AnimValueSize(type)) == 0;
}

void Put(std::vector<std::uint8_t>* out, const void* p, std::size_t n) {
    const auto* b = static_cast<const std::uint8_t*>(p);
    out->insert(out->end(), b, b + n);
}

}  // namespace

std::size_t AnimValueSize(std::uint8_t type) {
    switch (type) {
        case 0: return 1;
        case 1:
        case 2: return 4;
        case 3: return 16;
        default: return 0;
    }
}

bool DecodeAnim(std::span<const std::uint8_t> in, AnimBlock* out) {
    if (in.size() < kHeader) return false;
    AnimBlock b;
    std::uint16_t n = 0;
    std::memcpy(&b.count, in.data(), 2);
    std::memcpy(&b.hash, in.data() + 2, 4);
    std::memcpy(&n, in.data() + 6, 2);
    if (b.count > kAnimMaxVars || n > b.count) return false;
    std::size_t at = kHeader;
    b.entries.reserve(n);
    for (std::uint16_t k = 0; k < n; ++k) {
        if (at + 2 > in.size()) return false;
        std::uint16_t key;
        std::memcpy(&key, in.data() + at, 2);
        at += 2;
        AnimEntry e;
        e.index = key & 0x3FFF;
        e.type = static_cast<std::uint8_t>(key >> 14);
        const std::size_t size = AnimValueSize(e.type);
        if (e.index >= b.count || at + size > in.size()) return false;
        std::memcpy(e.value.data(), in.data() + at, size);
        at += size;
        bool sane = true;
        if (e.type == 2 || e.type == 3)
            for (std::size_t i = 0; i < size / 4; ++i) sane = sane && std::isfinite(e.value[i]) && std::fabs(e.value[i]) <= 1e6f;
        if (sane) b.entries.push_back(e);
        else ++b.dropped;  // some game variables hold such values (unused vec4 lanes): skip the entry, keep the rest
    }
    if (at != in.size()) return false;
    *out = std::move(b);
    return true;
}

void AnimEncoder::Reset() {
    hash_ = 0;
    sent_.clear();
    repeats_.clear();
    cursor_ = 0;
}

void AnimEncoder::Encode(const std::uint8_t* types, const std::array<float, 4>* values, std::size_t n,
                         std::uint32_t hash, std::size_t budget, std::vector<std::uint8_t>* out) {
    if (n > kAnimMaxVars) n = 0;  // not encodable: an empty block (the receiver then keeps what it has)
    if (hash != hash_ || sent_.size() != n) {  // a new table: the refresh slices carry it over
        hash_ = hash;
        sent_.assign(values, values + n);
        repeats_.assign(n, 0);
        cursor_ = 0;
    }
    for (std::size_t i = 0; i < n; ++i)
        if (!Same(types[i], sent_[i], values[i])) sent_[i] = values[i], repeats_[i] = kAnimRepeats;

    const std::size_t start = out->size();
    const auto count = static_cast<std::uint16_t>(n);
    std::uint16_t entries = 0;
    Put(out, &count, 2);
    Put(out, &hash, 4);
    Put(out, &entries, 2);
    std::size_t used = kHeader;
    std::vector<std::uint8_t> in_block(n, 0);
    auto add = [&](std::size_t i) {
        const std::size_t size = AnimValueSize(types[i]);
        if (size == 0 || used + 2 + size > budget) return false;
        const auto key = static_cast<std::uint16_t>(i | std::size_t{types[i]} << 14);
        Put(out, &key, 2);
        Put(out, values[i].data(), size);
        used += 2 + size;
        ++entries;
        in_block[i] = 1;
        return true;
    };
    for (unsigned r = kAnimRepeats; r >= 1; --r)  // the newest changes first
        for (std::size_t i = 0; i < n; ++i)
            if (repeats_[i] == r && !in_block[i] && add(i)) --repeats_[i];
    for (unsigned k = 0, tries = 0; n && k < kAnimRefresh && tries < n; ++tries) {
        const std::size_t i = cursor_;
        cursor_ = (cursor_ + 1) % n;
        if (in_block[i]) continue;
        if (!add(i)) break;
        ++k;
    }
    std::memcpy(out->data() + start + 6, &entries, 2);
}

}  // namespace ds2coop::net
