#pragma once
#include <cstdint>
#include <istream>
#include <string>
#include <unordered_map>
#include <vector>

namespace ds2coop::castload {

// An owned copy of the observation window. No game pointers cross threads.
struct RootKey { std::uint8_t bytes[16]{}; };
struct RootQuery {
    RootKey character;
    bool verification = false;
    std::vector<RootKey> candidates;
    std::vector<RootKey> matches;
};

inline bool ReadGraph(std::istream& in, std::string& graph) {
    graph.clear();
    in.seekg(0, std::ios::end);
    const auto size = static_cast<std::streamoff>(in.tellg());
    if (size <= 0 || size > 512LL * 1024 * 1024) return false;
    in.seekg(0);
    graph.resize(static_cast<std::size_t>(size));
    if (in.read(graph.data(), static_cast<std::streamsize>(size))) return true;
    graph.clear();
    return false;
}

struct RootIndex {
    std::string graph;
    std::unordered_map<std::string, bool> known;

    void Search(RootQuery& query) {
        query.matches.clear();
        if (graph.empty()) return;
        for (const auto& key : query.candidates) {
            const std::string bytes(reinterpret_cast<const char*>(key.bytes), 16);
            if (known.size() >= 8192) known.clear();
            const auto [where, fresh] = known.try_emplace(bytes, false);
            if (fresh) where->second = graph.find(bytes) != std::string::npos;
            if (where->second) query.matches.push_back(key);
            if (query.matches.size() == 8) break;
        }
    }
};
}  // namespace ds2coop::castload
