#pragma once
#include <string_view>

namespace ds2coop::game {
// The shared update also serves several other preview classes. Only an
// observed null on the exact ladder component is the reported failure.
constexpr bool DeferLadderPreview(bool read_ok, const void* data, std::string_view type) {
    return read_ok && !data && type == ".?AVDSLadderImaginaryMeshComponent@@";
}
}  // namespace ds2coop::game
