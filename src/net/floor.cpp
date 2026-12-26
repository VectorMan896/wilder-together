#include "net/floor.hpp"

#include <cmath>
#include <cstring>

namespace ds2coop::net {

namespace {

void Put8(std::vector<std::uint8_t>& o, std::uint8_t v) { o.push_back(v); }
void Put32(std::vector<std::uint8_t>& o, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) o.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
}
void Put64(std::vector<std::uint8_t>& o, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) o.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
}
void PutF(std::vector<std::uint8_t>& o, float f) {
    std::uint32_t v;
    std::memcpy(&v, &f, 4);
    Put32(o, v);
}
void PutD(std::vector<std::uint8_t>& o, double d) {
    std::uint64_t v;
    std::memcpy(&v, &d, 8);
    Put64(o, v);
}

struct Reader {
    std::span<const std::uint8_t> in;
    std::size_t at = 0;
    bool ok = true;
    std::uint8_t U8() { return at < in.size() ? in[at++] : (ok = false, 0); }
    std::uint32_t U32() {
        std::uint32_t v = 0;
        for (int i = 0; i < 4; ++i) v |= std::uint32_t{U8()} << (8 * i);
        return v;
    }
    std::uint64_t U64() {
        std::uint64_t v = 0;
        for (int i = 0; i < 8; ++i) v |= std::uint64_t{U8()} << (8 * i);
        return v;
    }
    float F() {
        const std::uint32_t v = U32();
        float f;
        std::memcpy(&f, &v, 4);
        if (!std::isfinite(f) || std::fabs(f) > 1e7f) ok = false;
        return f;
    }
    double D() {
        const std::uint64_t v = U64();
        double d;
        std::memcpy(&d, &v, 8);
        if (!std::isfinite(d) || std::fabs(d) > 1e7) ok = false;
        return d;
    }
};

void PutPlace(std::vector<std::uint8_t>& o, const FloorPlace& p) {
    for (double d : p.pos) PutD(o, d);
    for (float f : p.rot) PutF(o, f);
    PutF(o, p.case_life), PutF(o, p.contents_life), PutF(o, p.amount);
    Put8(o, p.has_block ? 1 : 0), Put32(o, p.v90);
    for (std::uint8_t b : p.v94) Put8(o, b);
    for (std::uint8_t b : p.block) Put8(o, p.has_block ? b : 0);
}
FloorPlace GetPlace(Reader& r) {
    FloorPlace p;
    for (double& d : p.pos) d = r.D();
    for (float& f : p.rot) {
        f = r.F();
        if (std::fabs(f) > 2) r.ok = false;
    }
    p.case_life = r.F(), p.contents_life = r.F(), p.amount = r.F();
    const std::uint8_t hb = r.U8();
    if (hb > 1) r.ok = false;
    p.has_block = hb == 1;
    p.v90 = r.U32();
    for (std::uint8_t& b : p.v94) b = r.U8();
    for (std::uint8_t& b : p.block) {
        b = r.U8();
        if (!p.has_block && b) r.ok = false;  // padding without a block
    }
    return p;
}
bool SamePlace(const FloorPlace& a, const FloorPlace& b) {
    for (int i = 0; i < 3; ++i)
        if (std::fabs(a.pos[i] - b.pos[i]) > 0.01) return false;
    for (int i = 0; i < 9; ++i)
        if (std::fabs(a.rot[i] - b.rot[i]) > 0.01f) return false;
    auto close = [](float x, float y) { return std::fabs(x - y) <= 0.005f * (std::fabs(x) + std::fabs(y) + 1e-3f); };
    return close(a.case_life, b.case_life) && close(a.contents_life, b.contents_life) && close(a.amount, b.amount) &&
           a.has_block == b.has_block && a.v90 == b.v90 && std::memcmp(a.v94, b.v94, sizeof(a.v94)) == 0 &&
           std::memcmp(a.block, b.block, sizeof(a.block)) == 0;
}

}  // namespace

bool Ground::SameAs(const Ground& o) const {
    if (entries.size() != o.entries.size() || results.size() != o.results.size()) return false;
    for (std::size_t i = 0; i < results.size(); ++i)
        if (results[i].req != o.results[i].req || results[i].result != o.results[i].result ||
            results[i].host_id != o.results[i].host_id)
            return false;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const GroundEntry &a = entries[i], &b = o.entries[i];
        if (a.host_id != b.host_id || a.name != b.name || a.flags != b.flags || a.guest_key != b.guest_key || a.link != b.link || a.dest != b.dest || a.dropper != b.dropper ||
            !SamePlace(a.place, b.place))
            return false;
    }
    return true;
}

std::vector<std::vector<std::uint8_t>> EncodeGround(const Ground& g) {
    const std::size_t n = g.entries.size() < kGroundMax ? g.entries.size() : kGroundMax;
    const std::size_t results = g.results.size() < kGroundResultsMax ? g.results.size() : kGroundResultsMax;
    const std::size_t chunks = n ? (n + kGroundEntriesPerChunk - 1) / kGroundEntriesPerChunk : 1;
    std::vector<std::vector<std::uint8_t>> out;
    for (std::size_t c = 0; c < chunks; ++c) {
        std::vector<std::uint8_t> o;
        const std::size_t first = c * kGroundEntriesPerChunk;
        const std::size_t count = n - first < kGroundEntriesPerChunk ? n - first : kGroundEntriesPerChunk;
        const std::size_t rcount = c == 0 ? results : 0;
        Put8(o, kMsgGround), Put8(o, 0), Put32(o, g.seq), Put8(o, static_cast<std::uint8_t>(c)),
            Put8(o, static_cast<std::uint8_t>(chunks));
        for (float f : g.center) PutF(o, f);
        PutF(o, g.radius);
        Put8(o, static_cast<std::uint8_t>(rcount)), Put8(o, static_cast<std::uint8_t>(count));
        for (std::size_t i = 0; i < rcount; ++i) {
            Put32(o, g.results[i].req), Put8(o, static_cast<std::uint8_t>(g.results[i].result));
            Put64(o, g.results[i].host_id);
        }
        for (std::size_t i = first; i < first + count; ++i) {
            const GroundEntry& e = g.entries[i];
            Put64(o, e.host_id), Put32(o, e.name), Put8(o, e.flags), Put32(o, e.guest_key), Put64(o, e.link), Put32(o, e.dest);
            PutPlace(o, e.place);
            if (!e.dropper.empty() && (!ValidName(e.dropper) || GroundOwner(e.flags) < 0 ||
                                        (e.flags & kGroundHeldByGuest))) return {};
            o.insert(o.end(), e.dropper.begin(), e.dropper.end());
            o.resize(o.size() + kNameMax - e.dropper.size(), 0);
        }
        out.push_back(std::move(o));
    }
    return out;
}

bool GroundAssembler::Add(std::span<const std::uint8_t> in) {
    if (in.size() < kGroundHeader || in[0] != kMsgGround || in[1]) return false;
    Reader r{in, 2};
    const std::uint32_t seq = r.U32();
    const std::uint8_t chunk = r.U8(), chunks = r.U8();
    if (!chunks || chunks > kGroundMaxChunks || chunk >= chunks) return false;
    float center[3];
    for (float& f : center) f = r.F();
    const float radius = r.F();
    const std::uint8_t rcount = r.U8(), count = r.U8();
    if (!r.ok || rcount > kGroundResultsMax || (chunk && rcount) || count > kGroundEntriesPerChunk ||
        in.size() != kGroundHeader + rcount * kGroundResult + count * kGroundEntry || radius < 0)
        return false;
    std::vector<GroundResult> results;
    for (int i = 0; i < rcount; ++i) {
        GroundResult x;
        x.req = r.U32();
        const std::uint8_t v = r.U8();
        if (v > 3) return false;
        x.result = static_cast<ClaimResult>(v);
        x.host_id = r.U64();
        results.push_back(x);
    }
    std::vector<GroundEntry> entries;
    for (int i = 0; i < count; ++i) {
        GroundEntry e;
        e.host_id = r.U64(), e.name = r.U32(), e.flags = r.U8(), e.guest_key = r.U32(), e.link = r.U64(), e.dest = r.U32();
        if (((e.flags & kGroundStored) && !(e.flags & kGroundHeldByGuest)) || (!(e.flags & kGroundHasOwner) && (e.flags & 0x60))) return false;
        e.place = GetPlace(r);
        bool padding = false;
        for (std::size_t j = 0; j < kNameMax; ++j) {
            const auto c = r.U8();
            if (!c) padding = true;
            else if (padding) return false;
            else e.dropper.push_back(static_cast<char>(c));
        }
        if (!e.dropper.empty() && (!ValidName(e.dropper) || GroundOwner(e.flags) < 0 ||
                                    (e.flags & kGroundHeldByGuest))) return false;
        entries.push_back(e);
    }
    if (!r.ok || r.at != in.size()) return false;
    if (have_taken_ && static_cast<std::int32_t>(seq - taken_seq_) <= 0) return true;  // old: already past it
    if (gathering_ && seq != seq_) {
        if (static_cast<std::int32_t>(seq - seq_) < 0) return true;  // older than the one being gathered
        gathering_ = false;
    }
    if (!gathering_) {
        gathering_ = true, seq_ = seq, chunks_ = chunks, got_ = 0;
        building_ = Ground{};
        building_.seq = seq;
        building_.entries.resize(std::size_t{chunks} * kGroundEntriesPerChunk);
    }
    if (chunks != chunks_) return false;
    if (got_ & (1u << chunk)) return true;
    got_ |= 1u << chunk;
    std::memcpy(building_.center, center, sizeof(center));
    building_.radius = radius;
    if (chunk == 0) building_.results = std::move(results);
    for (std::size_t i = 0; i < entries.size(); ++i) building_.entries[chunk * kGroundEntriesPerChunk + i] = entries[i];
    // Remember how many this chunk had: a short chunk is the last one.
    if (chunk + 1 == chunks) building_.entries.resize(std::size_t{chunk} * kGroundEntriesPerChunk + entries.size());
    if (got_ == (chunks >= 32 ? ~0u : (1u << chunks) - 1)) {
        done_ = std::move(building_);
        ready_ = true, gathering_ = false, have_taken_ = true, taken_seq_ = seq;
    }
    return true;
}

bool GroundAssembler::Take(Ground* out) {
    if (!ready_) return false;
    *out = std::move(done_);
    ready_ = false;
    return true;
}

void GroundAssembler::Reset() { *this = GroundAssembler{}; }

std::vector<std::uint8_t> EncodeFloorClaims(const FloorClaims& c) {
    const std::size_t n = c.claims.size() < kClaimsMax ? c.claims.size() : kClaimsMax;
    std::vector<std::uint8_t> o;
    Put8(o, kMsgFloorClaims), Put8(o, 0), Put32(o, c.seq), Put8(o, static_cast<std::uint8_t>(n)), Put8(o, 0);
    for (std::size_t i = 0; i < n; ++i) {
        const FloorClaim& x = c.claims[i];
        Put8(o, static_cast<std::uint8_t>(x.op)), Put32(o, x.req), Put64(o, x.host_id), Put32(o, x.guest_key),
            Put32(o, x.name);
        PutPlace(o, x.place);
        Put32(o, x.terminal);
    }
    return o;
}

bool DecodeFloorClaims(std::span<const std::uint8_t> in, FloorClaims* out) {
    if (in.size() < kClaimHeader || in[0] != kMsgFloorClaims || in[1] || in[7]) return false;
    Reader r{in, 2};
    FloorClaims c;
    c.seq = r.U32();
    const std::uint8_t n = r.U8();
    r.U8();
    if (n > kClaimsMax || in.size() != kClaimHeader + n * kClaimSize) return false;
    for (int i = 0; i < n; ++i) {
        FloorClaim x;
        const std::uint8_t op = r.U8();
        if (op < 1 || op > 8) return false;
        x.op = static_cast<ClaimOp>(op);
        x.req = r.U32(), x.host_id = r.U64(), x.guest_key = r.U32(), x.name = r.U32();
        x.place = GetPlace(r);
        x.terminal = r.U32();
        c.claims.push_back(x);
    }
    if (!r.ok || r.at != in.size()) return false;
    *out = std::move(c);
    return true;
}

}  // namespace ds2coop::net
