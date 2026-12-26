#include "net/recording.hpp"

#include <cstring>

namespace ds2coop::net {

namespace {
constexpr char kMagic[8] = {'W', 'T', 'R', 'E', 'C', '1', 0, 0};

void Put32(std::vector<std::uint8_t>& b, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) b.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
}
std::uint32_t Get32(const std::uint8_t* p) {
    return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}
}  // namespace

std::vector<std::uint8_t> EncodeRecordingHeader(std::uint32_t protocol, std::uint8_t recorder) {
    std::vector<std::uint8_t> b(kMagic, kMagic + 8);
    Put32(b, protocol);
    b.push_back(recorder);
    b.insert(b.end(), 3, 0);
    return b;
}

std::vector<std::uint8_t> EncodeRecordedMessage(std::uint32_t ms, std::uint8_t origin, std::span<const std::uint8_t> data) {
    if (data.empty() || data.size() > kMaxRecorded) return {};
    std::vector<std::uint8_t> b;
    b.reserve(kRecordedEntryHeader + data.size());
    Put32(b, ms);
    b.push_back(origin);
    b.push_back(0);
    b.push_back(static_cast<std::uint8_t>(data.size()));
    b.push_back(static_cast<std::uint8_t>(data.size() >> 8));
    b.insert(b.end(), data.begin(), data.end());
    return b;
}

bool DecodeRecording(std::span<const std::uint8_t> file, Recording* out) {
    *out = Recording{};
    if (file.size() < kRecordingHeader || std::memcmp(file.data(), kMagic, 8) != 0) return false;
    if (file[13] || file[14] || file[15]) return false;
    out->protocol = Get32(file.data() + 8);
    out->recorder = file[12];
    std::size_t at = kRecordingHeader;
    std::uint32_t last = 0;
    while (at < file.size()) {
        if (file.size() - at < kRecordedEntryHeader) {
            out->cut_short = true;
            break;
        }
        const std::uint8_t* p = file.data() + at;
        const std::uint32_t ms = Get32(p);
        const std::size_t size = p[6] | (p[7] << 8);
        if (p[5] != 0 || size == 0 || ms < last) return false;
        if (file.size() - at - kRecordedEntryHeader < size) {
            out->cut_short = true;
            break;
        }
        RecordedMessage m;
        m.ms = last = ms;
        m.origin = p[4];
        m.data.assign(p + kRecordedEntryHeader, p + kRecordedEntryHeader + size);
        out->messages.push_back(std::move(m));
        at += kRecordedEntryHeader + size;
    }
    return true;
}

}  // namespace ds2coop::net
