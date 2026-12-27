#include "net/scenesteps.hpp"

#include <algorithm>
#include <cstring>

namespace ds2coop::net {

std::vector<std::vector<std::uint8_t>> EncodeSceneSteps(const SceneSteps& s) {
    const std::size_t callers = std::min(s.callers.size(), kMaxSceneCallers);
    const std::size_t areas = std::min(s.areas.size(), kMaxSceneAreas);
    const std::size_t facts = std::min(s.facts.size(), kSceneFactsPerPart * kMaxSceneParts);
    const std::size_t parts = std::max<std::size_t>(1, (facts + kSceneFactsPerPart - 1) / kSceneFactsPerPart);
    std::vector<std::vector<std::uint8_t>> out;
    for (std::size_t p = 0; p < parts; ++p) {
        const std::size_t first = p * kSceneFactsPerPart, n = std::min(facts - first, kSceneFactsPerPart);
        const std::size_t here = p ? 0 : callers, connected = p ? 0 : areas;
        std::vector<std::uint8_t> m(kSceneHeader + here * kSceneCaller + connected * 4 + n * kSceneFact);
        m[0] = kMsgSceneSteps, m[1] = static_cast<std::uint8_t>(p), m[2] = static_cast<std::uint8_t>(parts);
        m[3] = static_cast<std::uint8_t>(here);
        std::memcpy(&m[4], &s.id, 4);
        std::memcpy(&m[8], &s.handle, 8);
        m[16] = static_cast<std::uint8_t>(connected);
        std::uint8_t* at = m.data() + kSceneHeader;
        for (std::size_t i = 0; i < here; ++i, at += kSceneCaller) {
            std::memcpy(at, s.callers[i].network, 16);
            std::memcpy(at + 16, &s.callers[i].node, 2);
        }
        for (std::size_t i = 0; i < connected; ++i, at += 4) std::memcpy(at, &s.areas[i], 4);
        for (std::size_t i = first; i < first + n; ++i, at += kSceneFact) {
            const SceneFact& f = s.facts[i];
            at[0] = f.kind, at[1] = f.flags, at[2] = f.context;
            std::memcpy(at + 3, f.key, 16);
            std::memcpy(at + 19, f.value, 16);
            std::memcpy(at + 35, f.initial, 16);
        }
        out.push_back(std::move(m));
    }
    return out;
}

bool SceneStepsIn::Add(std::span<const std::uint8_t> in) {
    if (in.size() < kSceneHeader || in[0] != kMsgSceneSteps || !in[2] || in[2] > kMaxSceneParts || in[1] >= in[2] ||
        in[3] > kMaxSceneCallers || in[16] > kMaxSceneAreas)
        return false;
    const std::size_t body = kSceneHeader + in[3] * kSceneCaller + in[16] * 4;
    if (in.size() < body || (in.size() - body) % kSceneFact || (in.size() - body) / kSceneFact > kSceneFactsPerPart) return false;
    SceneSteps s;
    std::memcpy(&s.id, &in[4], 4);
    std::memcpy(&s.handle, &in[8], 8);
    const std::uint8_t* at = in.data() + kSceneHeader;
    for (int i = 0; i < in[3]; ++i, at += kSceneCaller) {
        SceneCaller c;
        std::memcpy(c.network, at, 16);
        std::memcpy(&c.node, at + 16, 2);
        if (c.node >= kMaxSceneNode) return false;
        s.callers.push_back(c);
    }
    s.areas.resize(in[16]);
    for (std::uint32_t& area : s.areas) std::memcpy(&area, at, 4), at += 4;
    for (; at != in.data() + in.size(); at += kSceneFact) {
        SceneFact f;
        f.kind = at[0], f.flags = at[1], f.context = at[2];
        if (f.kind < 1 || f.kind > 3 || f.flags > 7 || f.context >= kSceneContexts) return false;
        std::memcpy(f.key, at + 3, 16);
        std::memcpy(f.value, at + 19, 16);
        std::memcpy(f.initial, at + 35, 16);
        s.facts.push_back(f);
    }
    if (s.id != id_ || s.handle != handle_ || have_.size() != in[2]) {  // another cutscene's
        id_ = s.id, handle_ = s.handle;
        parts_.assign(in[2], {}), have_.assign(in[2], false);
    }
    have_[in[1]] = true, parts_[in[1]] = std::move(s);
    return true;
}

bool SceneStepsIn::Take(std::uint64_t handle, SceneSteps* out) {
    if (have_.empty() || handle_ != handle || std::find(have_.begin(), have_.end(), false) != have_.end()) return false;
    *out = {id_, handle_, {}, {}, {}};
    for (const SceneSteps& p : parts_) {
        out->callers.insert(out->callers.end(), p.callers.begin(), p.callers.end());
        out->areas.insert(out->areas.end(), p.areas.begin(), p.areas.end());
        out->facts.insert(out->facts.end(), p.facts.begin(), p.facts.end());
    }
    return true;
}

}  // namespace ds2coop::net
