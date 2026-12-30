#pragma once
#include <algorithm>
#include <cstdint>
#include <iomanip>
#include <map>
#include <sstream>
#include <vector>
namespace ds2coop::presets {
struct Piece {
    unsigned code{}, amount{}, slot{}, stack{}, level{}, size{};
    float weight{};
    std::string label;
    bool matches(const Piece& p) const { return code == p.code && amount == p.amount; }
};
using List = std::vector<Piece>;
using Book = std::map<std::string,List>;
inline std::vector<int> Plan(const List& want, const List& have) {
    std::vector<int> result(want.size(), -1);
    std::vector<bool> used(have.size());
    for (int pass : {0,1}) for (size_t i=0;i<want.size();++i) {
        if (result[i]>=0) continue;
        const auto& w=want[i];
        for (size_t j=0;j<have.size();++j) {
            const auto& p=have[j];
            if (used[j] || !p.matches(w)) continue;
            if (!pass && (p.slot!=w.slot || p.stack!=w.stack || p.level!=w.level)) continue;
            used[j]=true;
            result[i]=static_cast<int>(j);
            break;
        }
    }
    return result;
}
inline bool Read(std::istream& in, Book& out) {
    Book data;
    std::string row;
    while (std::getline(in,row)) {
        std::istringstream line(row);
        std::string name;
        Piece p;
        if (row.size()>2048 || !(line>>std::quoted(name)>>p.code>>p.amount>>p.slot>>p.stack>>p.level>>p.size
            >>p.weight>>std::quoted(p.label)) || !(line>>std::ws).eof() || name.empty() || name.size()>63 ||
            !p.code || p.amount>65535 || p.slot>255 || p.stack>255 || p.level>255 ||
            data[name].size()>=512 || data.size()>32) return false;
        data[name].push_back(p);
    }
    if (in.bad()) return false;
    out.swap(data);
    return true;
}
inline void Write(std::ostream& o,const Book& data) {
    for (auto& [n,list]:data) for (auto& p:list)
        o<<std::quoted(n)<<' '<<p.code<<' '<<p.amount<<' '<<p.slot<<' '<<p.stack<<' '<<p.level<<' '
         <<p.size<<' '<<p.weight<<' '<<std::quoted(p.label)<<'\n';
}
void Panel();
}
