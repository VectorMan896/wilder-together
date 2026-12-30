#pragma once
#include <array>
#include <cstdint>
#include <vector>
namespace ds2coop::livery {
using Sample = std::array<std::uint8_t,0x600>;
inline std::vector<size_t> Candidates(const Sample& first,const Sample& changed,const Sample& restored) {
    std::vector<size_t> result;
    for (size_t i=0x20;i<first.size();++i)
        if (first[i]==restored[i] && first[i]!=changed[i]) result.push_back(i);
    return result;
}
}
