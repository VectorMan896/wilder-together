#include "net/enemies.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace ds2coop::net {

namespace {
void Put32(std::vector<std::uint8_t>& o, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) o.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
}
std::uint32_t Get32(std::span<const std::uint8_t> in, std::size_t at) {
    std::uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= std::uint32_t{in[at + i]} << (8 * i);
    return v;
}
bool AllZero(std::span<const std::uint8_t> in, std::size_t at, std::size_t n) {
    for (std::size_t i = 0; i < n; ++i)
        if (in[at + i]) return false;
    return true;
}
bool GoodFloat(float f) { return std::isfinite(f) && std::fabs(f) <= 1e7f; }
double Dist(const float a[3], const double b[3]) {
    const double dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}
}  // namespace

std::vector<std::uint8_t> EncodeEnemies(const Enemies& e, std::uint64_t now) {
    const std::size_t nd = std::min(e.defeats.size(), kEnemyDefeatsMax), nc = std::min(e.camps.size(), kEnemyCampsMax);
    std::vector<std::uint8_t> o = {kMsgEnemies, 0};
    Put32(o, e.seq);
    o.push_back(static_cast<std::uint8_t>(nd)), o.push_back(static_cast<std::uint8_t>(nc));
    for (std::size_t i = 0; i < nd; ++i) {
        const EnemyDefeat& d = e.defeats[i];
        const std::uint8_t flags = d.flags & 7;
        Put32(o, d.event);
        const auto elapsed = now >= d.since_ms ? now - d.since_ms : 0;
        const auto age = (std::min(elapsed, kKnockoutMs) + kEnemyAgeUnitMs - 1) / kEnemyAgeUnitMs;
        o.push_back(static_cast<std::uint8_t>(d.family)), o.push_back(d.type), o.push_back(flags);
        o.push_back(static_cast<std::uint8_t>(age));
        for (std::uint8_t b : d.uuid) o.push_back(flags & EnemyDefeat::kHasUuid ? b : 0);
        Put32(o, flags & EnemyDefeat::kHasCid ? d.cid : 0);
        for (float f : d.pos) {
            std::uint32_t v = 0;
            if (flags & EnemyDefeat::kHasPos) std::memcpy(&v, &f, 4);
            Put32(o, v);
        }
    }
    for (std::size_t i = 0; i < nc; ++i) {
        const EnemyCamp& c = e.camps[i];
        for (std::uint8_t b : c.uuid) o.push_back(b);
        o.push_back(c.kind), o.push_back(c.phase), o.push_back(c.members), o.push_back(c.loaded ? 1 : 0);
        Put32(o, c.dist_dm);
    }
    return o;
}

bool DecodeEnemies(std::span<const std::uint8_t> in, Enemies* out, std::uint64_t now) {
    if (in.size() < kEnemiesHeader || in[0] != kMsgEnemies || in[1]) return false;
    const std::size_t nd = in[6], nc = in[7];
    if (nd > kEnemyDefeatsMax || nc > kEnemyCampsMax ||
        in.size() != kEnemiesHeader + nd * kEnemyDefeatSize + nc * kEnemyCampSize)
        return false;
    Enemies e;
    e.seq = Get32(in, 2);
    std::size_t at = kEnemiesHeader;
    for (std::size_t i = 0; i < nd; ++i, at += kEnemyDefeatSize) {
        EnemyDefeat d;
        d.event = Get32(in, at);
        const std::uint8_t family = in[at + 4];
        d.type = in[at + 5], d.flags = in[at + 6];
        if (family > 2 || d.type > kLetGo || (d.flags & ~7) || in[at + 7] > kKnockoutMs / kEnemyAgeUnitMs) return false;
        if (d.type > 4 && (family != 1 || !(d.flags & EnemyDefeat::kHasUuid))) return false;
        const auto age = in[at + 7] * kEnemyAgeUnitMs;
        if (age > now) return false;
        d.since_ms = now - age;
        d.family = static_cast<EnemyFamily>(family);
        std::memcpy(d.uuid.data(), &in[at + 8], 16);
        if (!(d.flags & EnemyDefeat::kHasUuid) && !AllZero(in, at + 8, 16)) return false;
        d.cid = Get32(in, at + 24);
        if (!(d.flags & EnemyDefeat::kHasCid) && d.cid) return false;
        for (int k = 0; k < 3; ++k) {
            const std::uint32_t v = Get32(in, at + 28 + 4 * k);
            std::memcpy(&d.pos[k], &v, 4);
            if (!(d.flags & EnemyDefeat::kHasPos) ? v != 0 : !GoodFloat(d.pos[k])) return false;
        }
        e.defeats.push_back(d);
    }
    for (std::size_t i = 0; i < nc; ++i, at += kEnemyCampSize) {
        EnemyCamp c;
        std::memcpy(c.uuid.data(), &in[at], 16);
        c.kind = in[at + 16], c.phase = in[at + 17], c.members = in[at + 18];
        const std::uint8_t flags = in[at + 19];
        if (c.kind < 1 || c.kind > kCampArea || c.phase > (c.kind == kCampArea ? kAreaStory : 4) || flags > 1) return false;
        c.loaded = flags & 1;
        c.dist_dm = Get32(in, at + 20);
        e.camps.push_back(c);
    }
    *out = std::move(e);
    return true;
}

EnemyMatchResult MatchEnemy(const EnemyDefeat& d, std::span<const EnemyCandidate> here) {
    const bool by_uuid = d.flags & EnemyDefeat::kHasUuid, by_cid = d.flags & EnemyDefeat::kHasCid;
    const bool pos = d.flags & EnemyDefeat::kHasPos;
    EnemyMatchResult best, far_off, cid;
    for (std::size_t i = 0; i < here.size(); ++i) {
        const EnemyCandidate& c = here[i];
        const double dist = pos && c.has_pos ? Dist(d.pos, c.pos) : -1;
        const bool near = dist >= 0 && dist <= (by_uuid ? kEnemyPlaceGuardM : kEnemyCidGuardM);
        const bool near_cid = dist >= 0 && dist <= kEnemyCidGuardM;
        const bool same = by_uuid ? (c.has_uuid && c.uuid == d.uuid) : (by_cid && c.has_cid && c.cid == d.cid);
        if (same) {
            if (near && (best.index < 0 || dist < best.distance)) best = {EnemyMatch::match, static_cast<int>(i), dist};
            else if (!near && (far_off.index < 0 || (dist >= 0 && (far_off.distance < 0 || dist < far_off.distance))))
                far_off = {EnemyMatch::too_far, static_cast<int>(i), dist};
        } else if (by_uuid && by_cid && c.has_cid && c.cid == d.cid && near_cid &&
                   (cid.index < 0 || dist < cid.distance)) {
            cid = {EnemyMatch::cid_only, static_cast<int>(i), dist};
        }
    }
    if (best.index >= 0) return best;
    if (far_off.index >= 0) return far_off;
    if (cid.index >= 0) return cid;
    return {};
}

const char* EnemyMatchName(EnemyMatch m) {
    switch (m) {
        case EnemyMatch::match: return "the same enemy";
        case EnemyMatch::too_far: return "the same identity, too far away";
        case EnemyMatch::cid_only: return "the same content id only (another uuid)";
        default: return "nothing with that identity";
    }
}

bool EnemyDedup::First(int sender, std::uint32_t event) {
    if (sender < 0 || sender > 3) return false;
    std::vector<std::uint32_t>& s = seen_[sender];
    if (std::find(s.begin(), s.end(), event) != s.end()) return false;
    if (s.size() >= 256) s.erase(s.begin());
    s.push_back(event);
    return true;
}

void EnemyDedup::Clear(int sender) {
    if (sender >= 0 && sender <= 3) seen_[sender].clear();
}

}  // namespace ds2coop::net
