#include "net/posts.hpp"

#include <cmath>
#include <cstring>

namespace ds2coop::net {
namespace {

template <class T>
void Put(std::uint8_t* p, T v) {
    std::memcpy(p, &v, sizeof(v));
}
template <class T>
T Get(const std::uint8_t* p) {
    T v;
    std::memcpy(&v, p, sizeof(v));
    return v;
}
bool Finite(float v) { return std::isfinite(v); }
bool Place(const float p[3]) {
    for (int i = 0; i < 3; ++i)
        if (!std::isfinite(p[i]) || std::fabs(p[i]) > 1e6f) return false;
    return true;
}

}  // namespace

std::vector<std::uint8_t> EncodePost(const Post& p) {
    const std::size_t n = p.pieces.size() > kPostPiecesMax ? kPostPiecesMax : p.pieces.size();
    std::vector<std::uint8_t> out(kPostHeader + n * kPostPieceSize);
    out[0] = kMsgPost, out[2] = static_cast<std::uint8_t>(n), out[3] = p.slot_type;
    Put(&out[4], p.key.id), Put(&out[8], p.key.node);
    out[16] = p.carrier;
    for (int i = 0; i < 3; ++i) Put(&out[20 + 4 * i], p.pos[i]);
    for (std::size_t k = 0; k < n; ++k) {
        std::uint8_t* e = out.data() + kPostHeader + k * kPostPieceSize;
        const PostPiece& x = p.pieces[k];
        Put(e, x.host_id), Put(e + 8, x.name), Put(e + 12, x.case_life), Put(e + 16, x.contents_life),
            Put(e + 20, x.amount), Put(e + 24, x.link);
    }
    return out;
}

bool DecodePost(std::span<const std::uint8_t> in, Post* out) {
    if (in.size() < kPostHeader || in[0] != kMsgPost || in[1] || in[17] || in[18] || in[19]) return false;
    const std::size_t n = in[2];
    if (n > kPostPiecesMax || in.size() != kPostHeader + n * kPostPieceSize) return false;
    Post p;
    p.slot_type = in[3];
    p.key.id = Get<std::uint32_t>(&in[4]), p.key.node = Get<std::uint64_t>(&in[8]);
    p.carrier = in[16];
    for (int i = 0; i < 3; ++i) p.pos[i] = Get<float>(&in[20 + 4 * i]);
    if (!Place(p.pos)) return false;
    for (std::size_t k = 0; k < n; ++k) {
        const std::uint8_t* e = in.data() + kPostHeader + k * kPostPieceSize;
        PostPiece x;
        x.host_id = Get<std::uint64_t>(e), x.name = Get<std::uint32_t>(e + 8);
        x.case_life = Get<float>(e + 12), x.contents_life = Get<float>(e + 16), x.amount = Get<float>(e + 20);
        x.link = Get<std::uint64_t>(e + 24);
        if (!Finite(x.case_life) || !Finite(x.contents_life) || !Finite(x.amount)) return false;
        p.pieces.push_back(x);
    }
    *out = std::move(p);
    return true;
}

std::vector<std::uint8_t> EncodePostKeys(std::span<const PostKey> keys) {
    const std::size_t n = keys.size() > kPostKeysMax ? kPostKeysMax : keys.size();
    std::vector<std::uint8_t> out(4 + n * kPostKeySize);
    out[0] = kMsgPostKeys, out[2] = static_cast<std::uint8_t>(n);
    for (std::size_t k = 0; k < n; ++k) Put(&out[4 + k * kPostKeySize], keys[k].id), Put(&out[8 + k * kPostKeySize], keys[k].node);
    return out;
}

bool DecodePostKeys(std::span<const std::uint8_t> in, std::vector<PostKey>* out) {
    if (in.size() < 4 || in[0] != kMsgPostKeys || in[1] || in[3]) return false;
    const std::size_t n = in[2];
    if (n > kPostKeysMax || in.size() != 4 + n * kPostKeySize) return false;
    std::vector<PostKey> v(n);
    for (std::size_t k = 0; k < n; ++k)
        v[k].id = Get<std::uint32_t>(&in[4 + k * kPostKeySize]), v[k].node = Get<std::uint64_t>(&in[8 + k * kPostKeySize]);
    *out = std::move(v);
    return true;
}

std::vector<std::uint8_t> EncodePostOps(std::span<const PostOp> ops) {
    const std::size_t n = ops.size() > kPostOpsMax ? kPostOpsMax : ops.size();
    std::vector<std::uint8_t> out(4 + n * kPostOpSize);
    out[0] = kMsgPostOps, out[2] = static_cast<std::uint8_t>(n);
    for (std::size_t k = 0; k < n; ++k) {
        std::uint8_t* e = out.data() + 4 + k * kPostOpSize;
        const PostOp& o = ops[k];
        Put(e, o.id);
        e[2] = static_cast<std::uint8_t>(o.kind), e[3] = o.slot_type;
        Put(e + 4, o.key.id), Put(e + 8, o.key.node), Put(e + 16, o.host_id), Put(e + 24, o.kind == PostOpKind::put ? o.name : o.ticket);
        Put(e + 28, o.case_life), Put(e + 32, o.contents_life), Put(e + 36, o.amount);
        for (int i = 0; i < 3; ++i) Put(e + 40 + 4 * i, o.pos[i]);
    }
    return out;
}

bool DecodePostOps(std::span<const std::uint8_t> in, std::vector<PostOp>* out) {
    if (in.size() < 4 || in[0] != kMsgPostOps || in[1] || in[3]) return false;
    const std::size_t n = in[2];
    if (n == 0 || n > kPostOpsMax || in.size() != 4 + n * kPostOpSize) return false;
    std::vector<PostOp> v;
    for (std::size_t k = 0; k < n; ++k) {
        const std::uint8_t* e = in.data() + 4 + k * kPostOpSize;
        PostOp o;
        o.id = Get<std::uint16_t>(e);
        if (e[2] < 1 || e[2] > 8) return false;
        o.kind = static_cast<PostOpKind>(e[2]), o.slot_type = e[3];
        o.key.id = Get<std::uint32_t>(e + 4), o.key.node = Get<std::uint64_t>(e + 8);
        o.host_id = Get<std::uint64_t>(e + 16);
        if (o.kind == PostOpKind::put) o.name = Get<std::uint32_t>(e + 24);
        else {
            o.ticket = Get<std::uint32_t>(e + 24);
            if (!o.ticket || !o.host_id || o.host_id == ~0ull) return false;
        }
        o.case_life = Get<float>(e + 28), o.contents_life = Get<float>(e + 32), o.amount = Get<float>(e + 36);
        for (int i = 0; i < 3; ++i) o.pos[i] = Get<float>(e + 40 + 4 * i);
        if (!Finite(o.case_life) || !Finite(o.contents_life) || !Finite(o.amount) || !Place(o.pos)) return false;
        v.push_back(o);
    }
    *out = std::move(v);
    return true;
}

}  // namespace ds2coop::net
