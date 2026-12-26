#include "net/worn.hpp"

#include <cmath>
#include <cstring>

#include "net/link.hpp"
#include "net/roster.hpp"

namespace ds2coop::net {

namespace {
constexpr std::uint8_t kKnown =
    WornPart::kVisible | WornPart::kPinned | WornPart::kHelper2 | WornPart::kOffset | WornPart::kGlow |
    WornPart::kCharacter | WornPart::kLook;

void Put(std::vector<std::uint8_t>& out, const void* p, std::size_t n) {
    const auto* b = static_cast<const std::uint8_t*>(p);
    out.insert(out.end(), b, b + n);
}
void Header(std::vector<std::uint8_t>& out, std::uint32_t seq) {
    out.assign(kWornHeader, 0);
    out[0] = kMsgWorn;
    for (int i = 0; i < 4; ++i) out[4 + i] = static_cast<std::uint8_t>(seq >> (8 * i));
}
}  // namespace

namespace {
bool ValidModel(const MeshModel& model, const MeshSet& set) {
    if (model.art == decltype(model.art){} || model.switches.empty() || model.switches.size() > 2048) return false;
    for (const auto& old : set)
        if (model.SameModel(old)) return false;
    for (auto v : model.switches)
        if (v && (v < 4 || v > 7)) return false;
    return true;
}
}  // namespace

std::vector<std::uint8_t> EncodeMeshes(const MeshSet& set, std::uint32_t seq) {
    std::vector<std::uint8_t> out{kMsgMeshes, 0};
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>(seq >> (8 * i)));
    MeshSet sent;
    for (const auto& model : set) {
        if (sent.size() >= kMaxMeshModels) break;
        const auto n = model.switches.size();
        if (!ValidModel(model, sent) || out.size() + 19 + (n + 1) / 2 > kMaxRelayed) continue;
        Put(out, model.art.data(), 16);
        out.push_back(model.root ? 1 : 0);
        out.push_back(static_cast<std::uint8_t>(n));
        out.push_back(static_cast<std::uint8_t>(n >> 8));
        for (std::size_t i = 0; i < n; i += 2)
            out.push_back(static_cast<std::uint8_t>(model.switches[i] | (i + 1 < n ? model.switches[i + 1] << 4 : 0)));
        sent.push_back(model);
        ++out[1];
    }
    return out;
}

bool DecodeMeshes(std::span<const std::uint8_t> in, MeshSet* out, std::uint32_t* seq) {
    if (in.size() < 6 || in.size() > kMaxRelayed || in[0] != kMsgMeshes || in[1] > kMaxMeshModels) return false;
    MeshSet models;
    std::size_t pos = 6;
    for (unsigned i = 0; i < in[1]; ++i) {
        if (in.size() - pos < 19 || in[pos + 16] > 1) return false;
        MeshModel model;
        std::memcpy(model.art.data(), in.data() + pos, 16);
        model.root = in[pos + 16] != 0;
        const std::size_t n = in[pos + 17] | (in[pos + 18] << 8);
        pos += 19;
        if (!n || n > 2048 || (n + 1) / 2 > in.size() - pos) return false;
        if ((n & 1) && (in[pos + n / 2] & 0xf0)) return false;
        model.switches.reserve(n);
        for (std::size_t j = 0; j < n; ++j)
            model.switches.push_back((in[pos + j / 2] >> ((j & 1) * 4)) & 15);
        pos += (n + 1) / 2;
        if (!ValidModel(model, models)) return false;
        models.push_back(std::move(model));
    }
    if (pos != in.size()) return false;
    *seq = 0;
    for (int i = 0; i < 4; ++i) *seq |= std::uint32_t(in[2 + i]) << (8 * i);
    *out = std::move(models);
    return true;
}

bool ItemLook::Hat(std::uint8_t id) {
    return (id >= 0x39 && id <= 0x3B) || (id >= 0x4D && id <= 0x51) || id == 0x5F || id == 0x60;
}
bool ItemLook::Glasses(std::uint8_t id) { return (id >= 0x3C && id <= 0x40) || (id >= 0x54 && id <= 0x5B); }
bool ItemLook::Valid() const {
    if (colour > 31) return false;
    if (Hat(item)) return turned <= 1 && !lens && (!glasses || Glasses(glasses));
    return Glasses(item) && !turned && lens <= 4 && !glasses;
}

std::size_t WornPart::Size() const {
    return 17 + (flags & kPinned ? 16 : 0) + (flags & kHelper2 ? 16 : 0) + (flags & kOffset ? 64 : 0) +
           (flags & kGlow ? 48 : 0) + (flags & kLook ? 5 : 0) + (flags & kCharacter ? 1 : 0);
}

bool WornPart::SameAs(const WornPart& o) const {
    return flags == o.flags && guid == o.guid && (!(flags & kPinned) || helper == o.helper) &&
           (!(flags & kHelper2) || helper2 == o.helper2) &&
           (!(flags & kOffset) || std::memcmp(offset.data(), o.offset.data(), sizeof(offset)) == 0) &&
           (!(flags & kGlow) || glow == o.glow) && (!(flags & kLook) || look == o.look) &&
           (!(flags & kCharacter) || pieces == o.pieces);
}

bool Worn::SameAs(const Worn& o) const {
    if (parts.size() != o.parts.size()) return false;
    for (std::size_t i = 0; i < parts.size(); ++i)
        if (!parts[i].SameAs(o.parts[i])) return false;
    return true;
}

std::vector<std::vector<std::uint8_t>> EncodeWorn(const Worn& w, std::size_t max_size) {
    std::vector<std::vector<std::uint8_t>> chunks(1);
    Header(chunks.back(), w.seq);
    const std::size_t n = w.parts.size() < kMaxWornParts ? w.parts.size() : kMaxWornParts;
    for (std::size_t i = 0; i < n; ++i) {
        const WornPart& p = w.parts[i];
        const std::uint8_t flags = p.flags & kKnown & (p.flags & WornPart::kPinned ? 0xFF : ~(WornPart::kHelper2 | WornPart::kOffset));
        WornPart q = p;
        q.flags = flags;
        if (kWornHeader + q.Size() > max_size) continue;  // never fits
        if (chunks.back().size() + q.Size() > max_size) {
            if (chunks.size() == kMaxWornChunks) break;
            chunks.emplace_back();
            Header(chunks.back(), w.seq);
        }
        auto& out = chunks.back();
        out.push_back(flags);
        Put(out, q.guid.data(), 16);
        if (flags & WornPart::kPinned) Put(out, q.helper.data(), 16);
        if (flags & WornPart::kHelper2) Put(out, q.helper2.data(), 16);
        if (flags & WornPart::kOffset) Put(out, q.offset.data(), 64);
        if (flags & WornPart::kGlow) Put(out, q.glow.data(), 48);
        if (flags & WornPart::kLook) {
            const std::uint8_t look[5] = {q.look.item, q.look.colour, q.look.turned, q.look.lens, q.look.glasses};
            Put(out, look, 5);
        }
        if (flags & WornPart::kCharacter) out.push_back(q.pieces);
        ++out[3];
    }
    for (std::size_t i = 0; i < chunks.size(); ++i) {
        chunks[i][1] = static_cast<std::uint8_t>(i);
        chunks[i][2] = static_cast<std::uint8_t>(chunks.size());
    }
    return chunks;
}

bool DecodeWornChunk(std::span<const std::uint8_t> in, WornChunk* out) {
    if (in.size() < kWornHeader || in[0] != kMsgWorn || !in[2] || in[2] > kMaxWornChunks || in[1] >= in[2]) return false;
    WornChunk c;
    c.index = in[1], c.count = in[2];
    for (int i = 0; i < 4; ++i) c.seq |= std::uint32_t{in[4 + i]} << (8 * i);
    std::size_t at = kWornHeader;
    for (int k = 0; k < in[3]; ++k) {
        if (at + 17 > in.size()) return false;
        WornPart p;
        p.flags = in[at];
        if ((p.flags & ~kKnown) || (!(p.flags & WornPart::kPinned) && (p.flags & (WornPart::kHelper2 | WornPart::kOffset))))
            return false;
        if ((p.flags & WornPart::kCharacter) && !p.Character()) return false;
        if (at + p.Size() > in.size()) return false;
        std::memcpy(p.guid.data(), &in[at + 1], 16);
        at += 17;
        if (p.flags & WornPart::kPinned) std::memcpy(p.helper.data(), &in[at], 16), at += 16;
        if (p.flags & WornPart::kHelper2) std::memcpy(p.helper2.data(), &in[at], 16), at += 16;
        if (p.flags & WornPart::kOffset) {
            std::memcpy(p.offset.data(), &in[at], 64), at += 64;
            for (float f : p.offset)
                if (!std::isfinite(f)) return false;
        }
        if (p.flags & WornPart::kGlow) std::memcpy(p.glow.data(), &in[at], 48), at += 48;
        if (p.flags & WornPart::kLook) {
            p.look = {in[at], in[at + 1], in[at + 2], in[at + 3], in[at + 4]}, at += 5;
            if (!p.look.Valid()) return false;
        }
        if (p.flags & WornPart::kCharacter) p.pieces = in[at++];
        c.parts.push_back(p);
    }
    if (at != in.size()) return false;
    *out = std::move(c);
    return true;
}

bool WornAssembler::Add(const WornChunk& c, Worn* out) {
    if (have_done_ && !SeqAccept(c.seq, done_seq_)) return false;  // that set or an older one is done
    if (!gathering_ || c.seq != seq_ || c.count != count_) {
        if (gathering_ && c.seq != seq_ && !SeqAccept(c.seq, seq_)) return false;  // older than the one being gathered
        gathering_ = true, seq_ = c.seq, count_ = c.count, got_ = 0;
    }
    chunks_[c.index] = c.parts;
    got_ |= 1u << c.index;
    if (got_ != (1u << count_) - 1) return false;
    Worn w;
    w.seq = seq_;
    for (std::uint8_t i = 0; i < count_; ++i)
        for (const WornPart& p : chunks_[i])
            if (w.parts.size() < kMaxWornParts) w.parts.push_back(p);
    have_done_ = true, done_seq_ = seq_, gathering_ = false;
    *out = std::move(w);
    return true;
}

}  // namespace ds2coop::net
