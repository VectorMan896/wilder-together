#include "net/weather.hpp"

#include <cmath>
#include <cstring>

namespace ds2coop::net {
namespace {

bool FiniteAt(const std::uint8_t* p) {
    float f;
    std::memcpy(&f, p, 4);
    return std::isfinite(f);
}

}  // namespace

std::vector<std::vector<std::uint8_t>> EncodeWeather(std::uint8_t map, float host_seconds,
                                                     std::span<const WeatherEntry> entries) {
    std::vector<std::vector<std::uint8_t>> out;
    const std::size_t total = entries.size() > kWeatherRegions ? kWeatherRegions : entries.size();
    for (std::size_t first = 0; first < total; first += kWeatherPerMsg) {
        const std::size_t n = total - first < kWeatherPerMsg ? total - first : kWeatherPerMsg;
        std::vector<std::uint8_t> m(kWeatherHeader + n * kWeatherEntry);
        m[0] = kMsgWeather;
        m[1] = map;
        m[2] = static_cast<std::uint8_t>(first);
        m[3] = static_cast<std::uint8_t>(n);
        std::memcpy(m.data() + 4, &host_seconds, 4);
        for (std::size_t k = 0; k < n; ++k)
            std::memcpy(m.data() + kWeatherHeader + k * kWeatherEntry, entries[first + k].data(), kWeatherEntry);
        out.push_back(std::move(m));
    }
    return out;
}

bool DecodeWeather(std::span<const std::uint8_t> in, WeatherChunk* out) {
    if (in.size() < kWeatherHeader || in[0] != kMsgWeather || in[1] > 3) return false;
    const std::size_t first = in[2], n = in[3];
    if (n == 0 || n > kWeatherPerMsg || first + n > kWeatherRegions || in.size() != kWeatherHeader + n * kWeatherEntry)
        return false;
    if (in[8] || in[9] || in[10] || in[11] || !FiniteAt(in.data() + 4)) return false;
    WeatherChunk c;
    c.map = in[1];
    c.first = static_cast<std::uint8_t>(first);
    std::memcpy(&c.host_seconds, in.data() + 4, 4);
    for (std::size_t k = 0; k < n; ++k) {
        const std::uint8_t* e = in.data() + kWeatherHeader + k * kWeatherEntry;
        std::uint32_t type;
        std::memcpy(&type, e, 4);
        if (type > kWeatherMaxForecast || !FiniteAt(e + 4) || !FiniteAt(e + 8)) return false;
        for (std::size_t i = kWeatherTimeline; i < kWeatherTimelineEnd; ++i)
            if (e[i] > kWeatherMaxState) return false;
        WeatherEntry w;
        std::memcpy(w.data(), e, kWeatherEntry);
        c.entries.push_back(w);
    }
    *out = std::move(c);
    return true;
}

}  // namespace ds2coop::net
