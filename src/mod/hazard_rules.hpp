#pragma once
#include <array>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include "net/events.hpp"

namespace ds2coop::hazards {
using Ms = std::uint64_t;
using Point = std::array<double,3>;
constexpr unsigned char kFlag=0xD0;
constexpr unsigned Signature(const char* s) {
    unsigned v=2166136261u;
    while (*s) v=(v*16777619u)^static_cast<unsigned char>(*s++);
    return v;
}
struct Rule {
    unsigned char kind;
    const char* sound;
    const char* label;
    bool positioned;
    unsigned hold;
    const char* test;
    unsigned group() const { return kind>=8 && kind<=11 ? 8u : unsigned(kind); }
};
inline constexpr Rule rules[] = {
    {1,"sd_sfx_avalanche","Avalanche",false,10000,"hazard-snow"},
    {2,"sd_sfx_rock_large_impact_rolling_lp","Possible rockfall",true,8000,"hazard-rock"},
    {3,"sd_sfx_rock_medium_impact_rolling_lp","Rolling rocks",true,8000,"hazard-rock"},
    // Slope signals. The snow state can also arrive before a sound.
    // Rolling impacts are ambiguous without independent sources.
    // Never use the distant ambient bed as evidence.

    {4,"sd_sfx_hud_flood_warning","Flood warning",false,15000,"hazard-flood"},
    {5,"sd_env_stream_strong_flood_front","Flood front",true,6000,"hazard-flood"},
    {6,"sd_env_stream_strong_flood_end","Flood receding",true,6000,"hazard-flood"},
    {7,"sd_sfx_hud_flood_end_alert","Flood end alert",false,15000,"hazard-flood"},
    // Water signals. Keep warnings distinct from front and recession.
    // HUD sounds have no reliable world-space source.
    // The two phases must not suppress one another.

    {8,"sd_env_wildfire_flame_for_forest_fire_spread_s","Wildfire spread",true,8000,"hazard-wildfire"},
    {9,"sd_env_wildfire_flame_for_forest_fire_spread_m","Wildfire spread",true,8000,"hazard-wildfire"},
    {10,"sd_env_wildfire_flame_for_forest_fire_spread_l","Wildfire spread",true,8000,"hazard-wildfire"},
    {11,"sd_env_wildfire_tree_fire_lp","Wildfire tree",true,8000,"hazard-wildfire"},
    // Vegetation signals. Exclude damage and ignition from ordinary weapons.
    // A loop announces its start only. No persistent burn is inferred.
    // Zero is reserved for unsupported kinds.
    {0,nullptr,nullptr,false,0,nullptr}
};
inline const Rule* Find(unsigned kind) {
    for (auto& r:rules) if (kind && r.kind==kind) return &r;
    return nullptr;
}
inline const Rule* Event(unsigned id) {
    static const auto ids=[]{
        std::array<unsigned,std::size(rules)> a{};
        for (size_t i=0;i<a.size();++i) if (rules[i].sound) a[i]=Signature(rules[i].sound);
        return a;
    }();
    for (size_t i=0;i<ids.size();++i) if (id && id==ids[i]) return &rules[i];
    return nullptr;
}
inline double Distance(const Point& a,const Point& b) {
    return std::hypot(a[0]-b[0],a[1]-b[1],a[2]-b[2]);
}
inline bool Valid(const Point& p) {
    for (double v:p) if (!std::isfinite(v) || std::abs(v)>1e7) return false;
    return true;
}
inline net::WorldEvent Pack(unsigned char kind,unsigned char map,const Point& pos) {
    net::WorldEvent e;
    e.kind=net::EventKind::world;
    e.flag=kFlag;
    e.guid[0]=kind;
    e.guid[1]=map;
    std::copy(pos.begin(),pos.end(),e.pos);
    return e;
}
inline const Rule* Decode(const net::WorldEvent& e,int map,Point& p) {
    if (map<0 || map>3 || e.kind!=net::EventKind::world || e.flag!=kFlag || e.guid[1]!=map) return nullptr;
    for (size_t i=2;i<e.guid.size();++i) if (e.guid[i]) return nullptr;
    for (auto v:e.state) if (v) return nullptr;
    for (auto v:e.rot) if (v!=0) return nullptr;
    std::copy_n(e.pos,3,p.begin());
    return Valid(p)?Find(e.guid[0]):nullptr;
}
// The sound of a flood front also belongs to ordinary fast rivers (test 2026-12-29: ten "floods" in 15 minutes, none there). It counts only
// after the game's own flood warning.
struct FloodWatch {
    static constexpr Ms kAfterWarning=10*60*1000;
    Ms warned{};
    bool Real(unsigned kind,Ms now) {
        if (kind==4) warned=now;
        return (kind!=5 && kind!=6) || (warned && now-warned<=kAfterWarning);
    }
};
struct Gate {
    struct Seen { unsigned kind{}; Point at{}; Ms until{}; };
    std::array<Seen,24> seen{};
    size_t cursor{};
    bool Allow(const Rule& r,const Point& pos,Ms now) {
        for (const auto& s:seen)
            if (s.kind==r.group() && now<s.until && Distance(pos,s.at)<60) return false;
        seen[cursor++%seen.size()]={r.group(),pos,now+r.hold};
        return true;
    }
};
}
