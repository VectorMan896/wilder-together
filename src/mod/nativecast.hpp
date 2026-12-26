#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "mod/castindex.hpp"

namespace ds2coop::nativecast {

using Key = std::array<std::uint8_t, 16>;

inline std::string Hex(const Key& key) {
    constexpr char digits[] = "0123456789ABCDEF";
    std::string result;
    result.reserve(32);
    for (auto b : key) {
        result += digits[b >> 4];
        result += digits[b & 15];
    }
    return result;
}

constexpr std::string_view Subject(std::string_view body) {
    for (const auto& look : castload::kLooks) {
        if (body != look.key) continue;
        if (look.who == "Neil Vana") return "Neil";
        if (look.who == "Tomorrow" || look.who == "Rainy" || look.who == "Fragile") return look.who;
    }
    // Whole models outside the short picker. Never match an arbitrary label or a hair part.
    if (body == "0CD8A21390A2477AADF9A33BABF5790E") return "Fragile";
    for (const auto& scan : castload::kScanBodies) {
        if (body != scan.key || scan.name.find('?') != std::string_view::npos) continue;
        if (scan.name.starts_with("Fragile,")) return "Fragile";
        if (scan.name.starts_with("Neil Vana")) return "Neil";
    }
    return {};
}

// Read a Decima array header and copy values now. The hook must never queue
// a pointer into a setup which the stream thread can release on return.
template<class Read, class Visit>
bool Array(std::uintptr_t header, std::size_t stride, Read read, Visit visit) {
    std::int32_t count{};
    std::uintptr_t data{};
    if (!header || header > UINTPTR_MAX - 16 || !stride || !read(header, count) || count < 0 || count > 256)
        return false;
    if (!count) return true;
    if (!read(header + 8, data) || !data || std::size_t(count) > (UINTPTR_MAX - data) / stride) return false;
    for (int i = 0; i < count; ++i)
        if (!visit(data + i * stride)) return false;
    return true;
}

enum class Control { unknown, absent, listed, current, bound };
inline Control Compare(const Key& setup, const std::vector<Key>& list, bool complete,
                       const Key& current, bool attached) {
    if (setup == Key{}) return Control::unknown;
    for (const auto& entry : list)
        if (entry == setup) {
            if (current != setup) return Control::listed;
            return attached ? Control::bound : Control::current;
        }
    return complete ? Control::absent : Control::unknown;
}

void Observe(const void* object, const unsigned char* stream_key);
void Report(const std::vector<Key>& list, bool complete, const Key& current, bool attached);

}  // namespace ds2coop::nativecast
