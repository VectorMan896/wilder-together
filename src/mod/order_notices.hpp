#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

namespace ds2coop::orderlog {

struct OrderOutput {
    bool log;
    bool notify;
};

constexpr OrderOutput OutputFor(unsigned logged, bool share) {
    return {logged < 400, share};
}

// A local-only observation (including a refusal) cannot consume a future
// accepted start's notice. Repeated observations in the same window stay quiet.
class RecentStarts {
    struct Entry {
        std::uint64_t handle, time;
        bool shared;
    };
    std::vector<Entry> entries;
public:
    bool First(std::uint64_t handle, std::uint64_t now, bool share) {
        std::erase_if(entries, [now](const Entry& e) { return now - e.time > 30000; });
        for (auto& e : entries) {
            if (e.handle != handle) continue;
            if (!share || e.shared) return false;
            e = {handle, now, true};
            return true;
        }
        entries.push_back({handle, now, share});
        return true;
    }
};

// The story orders finished here in the last 30 s, whoever handed them in.
class RecentFinishes {
    struct Entry {
        std::uint64_t handle, time;
    };
    std::vector<Entry> entries;
public:
    void Add(std::uint64_t handle, std::uint64_t now) {
        std::erase_if(entries, [&](const Entry& e) { return e.handle == handle || (now > e.time && now - e.time >= 30000); });
        entries.push_back({handle, now});
    }
    bool Has(std::uint64_t handle, std::uint64_t now) const {
        return std::any_of(entries.begin(), entries.end(), [&](const Entry& e) { return e.handle == handle && (now < e.time || now - e.time < 30000); });
    }
};

}  // namespace ds2coop::orderlog
