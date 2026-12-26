#pragma once
// A recording of the messages other players sent (record_partner=1), played back later in a game on its own as a
// "ghost partner" (replay_partner=<file>): one session with a tester, many solo retries of the same moments.
// The file: a header, then one entry per message, in the order they arrived.
//   header, 16 bytes: "WTREC1\0\0", protocol version u32, the recorder's player u8, 3 zero bytes
//   entry: ms u32 (since the recording started), origin u8, a zero byte, size u16 (1..kMaxRecorded), the message
// A file cut short (the game closed mid-write) reads up to its last whole entry.
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace ds2coop::net {

inline constexpr std::size_t kRecordingHeader = 16, kRecordedEntryHeader = 8, kMaxRecorded = 65535;

struct RecordedMessage {
    std::uint32_t ms = 0;
    std::uint8_t origin = 0;
    std::vector<std::uint8_t> data;
};

struct Recording {
    std::uint32_t protocol = 0;
    std::uint8_t recorder = 0;  // the recording game's player number
    std::vector<RecordedMessage> messages;
    bool cut_short = false;     // bytes after the last whole entry (ignored)
};

std::vector<std::uint8_t> EncodeRecordingHeader(std::uint32_t protocol, std::uint8_t recorder);
// Empty if the message is empty or longer than kMaxRecorded.
std::vector<std::uint8_t> EncodeRecordedMessage(std::uint32_t ms, std::uint8_t origin, std::span<const std::uint8_t> data);
// False on a bad header, an entry out of time order or with a bad size / padding.
bool DecodeRecording(std::span<const std::uint8_t> file, Recording* out);

}  // namespace ds2coop::net
