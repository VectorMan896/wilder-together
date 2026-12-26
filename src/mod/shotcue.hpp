#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace ds2coop::shotcue {

// Short original stereo PCM effect. Both channels receive the same dry signal,
// then each voice sets its own distance and left/right gains.
constexpr int rate = 24000;
using Clip = std::array<std::int16_t, rate / 4 * 2>;
inline void Generate(Clip& clip) {
    std::uint32_t seed = 7183;
    float low = 0, phase = 0;
    for (int i = 0; i < rate / 4; ++i) {
        const float t = float(i) / rate;
        seed = seed * 1664525u + 1013904223u;
        const float noise = float(seed >> 8) / 8388608.f - 1.f;
        low += .24f * (noise - low);
        phase += (95.f + 125.f * std::exp(-75.f*t)) * 6.283185f / rate;
        const float snap = (noise-low) * std::exp(-145.f*t);
        const float body = std::sin(phase) * std::exp(-37.f*t);
        const float tail = low * std::exp(-18.f*t);
        const float x = std::clamp(.62f*snap + .51f*body + .85f*tail, -1.f, 1.f);
        const float fade = std::clamp((.25f-t)*120.f, 0.f, 1.f);
        clip[2*i] = clip[2*i+1] = static_cast<std::int16_t>(x * fade * 26000);
    }
}
inline float Gain(double metres) {
    if (!(metres >= 0 && metres < 80)) return 0;
    return float(.58 * (1 - metres / 80) / (1 + metres / 13));
}

}  // namespace ds2coop::shotcue
