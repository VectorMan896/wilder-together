#pragma once
// Weather (docs/link-protocol.md type 17; issue #35): the host's forecast table goes to its guests, who copy it into
// their own world. Each world rolls its own forecasts (on loading and at re-rolls, docs/re/weather.md), so without
// this two players stand in different weather. Host -> guests only, not relayed:
//   [0] 17  [1] map (0..3, DSWeatherManager +0x68C0)  [2] first region (0..63)  [3] count (1..kWeatherPerMsg)
//   [4..7] the host's game seconds (f32, +0x68C8)  [8..11] zero
//   then count x 0x60 bytes: the region entries as they are in the host's manager (+0 u32 forecast type, +4 / +8 f32
//   the forecast window in the host's game seconds, +0x0C..+0x5B one EDSWeatherStateType byte per time step,
//   +0x5C..+0x5F as is).
// The whole table (64 regions) goes in kWeatherMsgs messages every kWeatherEveryMs; a lost one is replaced by the next.
// The receiver moves the window into its own game seconds before writing it.
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace ds2coop::net {

inline constexpr std::uint8_t kMsgWeather = 17;
inline constexpr std::size_t kWeatherHeader = 12, kWeatherEntry = 0x60, kWeatherRegions = 64, kWeatherPerMsg = 11;
inline constexpr std::size_t kWeatherMsgs = (kWeatherRegions + kWeatherPerMsg - 1) / kWeatherPerMsg;
inline constexpr std::uint64_t kWeatherEveryMs = 2000;
inline constexpr std::uint32_t kWeatherMaxForecast = 14;  // EDSWeatherForecastType (13 named; 14 = "none" to the setter)
inline constexpr std::uint8_t kWeatherMaxState = 11;      // EDSWeatherStateType 0..11
inline constexpr std::size_t kWeatherTimeline = 0x0C, kWeatherTimelineEnd = 0x5C;

using WeatherEntry = std::array<std::uint8_t, kWeatherEntry>;

struct WeatherChunk {
    std::uint8_t map = 0;
    std::uint8_t first = 0;
    float host_seconds = 0.0f;
    std::vector<WeatherEntry> entries;  // 1..kWeatherPerMsg, regions first, first + 1, ...
};

// The table as messages: regions 0..entries.size()-1 (at most kWeatherRegions) in chunks of kWeatherPerMsg.
std::vector<std::vector<std::uint8_t>> EncodeWeather(std::uint8_t map, float host_seconds,
                                                     std::span<const WeatherEntry> entries);
// False for a malformed one: wrong type or size, a map above 3, regions past 63, no entry or too many, nonzero
// padding, a seconds value or window not finite, a forecast type above kWeatherMaxForecast, a timeline byte above
// kWeatherMaxState. Checked whole: what passes is written into the game's memory.
bool DecodeWeather(std::span<const std::uint8_t> in, WeatherChunk* out);

}  // namespace ds2coop::net
