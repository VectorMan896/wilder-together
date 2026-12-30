#pragma once
#include <algorithm>
#include <cstdint>
#include <vector>
#include "net/music.hpp"
namespace ds2coop::jukebox {
inline bool Fresh(std::uint64_t now,std::uint64_t stamp) {
    return now>=stamp && now-stamp<3*net::kMusicRepeatMs;
}
struct Queue {
    std::vector<int> ids;
    bool Add(int id) {
        if (id<=0 || ids.size()>=64) return false;
        ids.push_back(id);
        return true;
    }
    template<class Available> int Next(Available available) {
        while (!ids.empty()) {
            const int id=ids.front();
            ids.erase(ids.begin());
            if (available(id)) return id;
        }
        return 0;
    }
};
}
