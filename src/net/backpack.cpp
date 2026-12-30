#include "net/backpack.hpp"

#include <cmath>
#include <cstring>

namespace ds2coop::net {

namespace {

void Put16(std::uint8_t* p, std::uint16_t v) { p[0] = static_cast<std::uint8_t>(v), p[1] = static_cast<std::uint8_t>(v >> 8); }
void Put32(std::uint8_t* p, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = static_cast<std::uint8_t>(v >> (8 * i));
}
std::uint16_t Get16(const std::uint8_t* p) { return static_cast<std::uint16_t>(p[0] | (p[1] << 8)); }
std::uint32_t Get32(const std::uint8_t* p) {
    std::uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= std::uint32_t{p[i]} << (8 * i);
    return v;
}
void PutF(std::uint8_t* p, float f) {
    std::uint32_t v;
    std::memcpy(&v, &f, 4);
    Put32(p, v);
}
float GetF(const std::uint8_t* p) {
    const std::uint32_t v = Get32(p);
    float f;
    std::memcpy(&f, &v, 4);
    return f;
}

}  // namespace

std::vector<std::uint8_t> EncodeBackpack(const Backpack& b) {
    const std::size_t n = b.cells.size() < kBackpackCells ? b.cells.size() : kBackpackCells;
    std::vector<std::uint8_t> out(kBackpackHeader + n * kBackpackCell + (b.place.off ? kBackpackPlace : 0), 0);
    out[0] = kMsgBackpack;
    Put32(&out[2], b.seq);
    out[6] = b.accessory[0], out[7] = b.accessory[1];
    PutF(&out[8], b.colour);
    out[12] = b.rain_on, out[13] = b.rain_level;
    PutF(&out[14], b.rain_durability);
    Put16(&out[18], b.wear);
    out[20] = static_cast<std::uint8_t>(n);
    out[21] = b.place.off ? 1 : 0;
    for (std::size_t i = 0; i < n; ++i) {
        const BackpackCell& c = b.cells[i];
        std::uint8_t* p = &out[kBackpackHeader + i * kBackpackCell];
        p[0] = c.index, p[1] = c.type;
        Put32(p + 2, c.id);
        p[6] = c.enabled;
        Put16(p + 7, c.rotation);
        Put16(p + 9, c.flags);
    }
    if (b.place.off) {  // x64 Windows: the machine order is already little-endian
        std::uint8_t* p = &out[kBackpackHeader + n * kBackpackCell];
        std::memcpy(p, b.place.pos, 24);
        std::memcpy(p + 24, b.place.rot, 36);
    }
    return out;
}

bool DecodeBackpack(std::span<const std::uint8_t> in, Backpack* out) {
    if (in.size() < kBackpackHeader || in[0] != kMsgBackpack || in[1] || in[21] > 1) return false;
    const std::size_t n = in[20];
    if (n > kBackpackCells || in.size() != kBackpackHeader + n * kBackpackCell + in[21] * kBackpackPlace) return false;
    Backpack b;
    b.seq = Get32(&in[2]);
    b.accessory[0] = in[6], b.accessory[1] = in[7];
    b.colour = GetF(&in[8]);
    b.rain_on = in[12], b.rain_level = in[13];
    b.rain_durability = GetF(&in[14]);
    b.wear = Get16(&in[18]);
    if (b.accessory[0] > 8 || b.accessory[1] > 8 || b.rain_on > 1 || b.rain_level > 2 || !std::isfinite(b.colour) ||
        b.colour < 0 || b.colour >= 64 || !std::isfinite(b.rain_durability) || b.rain_durability < 0)
        return false;
    bool seen[kBackpackCells] = {};
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint8_t* p = &in[kBackpackHeader + i * kBackpackCell];
        BackpackCell c;
        c.index = p[0], c.type = p[1];
        c.id = Get32(p + 2);
        c.enabled = p[6];
        c.rotation = Get16(p + 7);
        c.flags = Get16(p + 9);
        if (c.index >= kBackpackCells || seen[c.index] || c.type < 1 || c.type > 94 || c.id == 0 || c.enabled > 1)
            return false;
        for (const BackpackCell& o : b.cells)
            if (o.id == c.id) return false;
        seen[c.index] = true;
        b.cells.push_back(c);
    }
    if (in[21]) {
        const std::uint8_t* p = &in[kBackpackHeader + n * kBackpackCell];
        b.place.off = true;
        std::memcpy(b.place.pos, p, 24);
        std::memcpy(b.place.rot, p + 24, 36);
        for (double v : b.place.pos)  // the pose's limits
            if (!std::isfinite(v) || std::fabs(v) > 1e7) return false;
        for (float v : b.place.rot)
            if (!std::isfinite(v) || std::fabs(v) > 2.0f) return false;
    }
    *out = std::move(b);
    return true;
}

}  // namespace ds2coop::net
