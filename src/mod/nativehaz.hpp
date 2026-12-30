#pragma once
#include <cmath>
#include <cstring>
#include "net/events.hpp"

namespace ds2coop::nativehaz {
using Id = std::array<std::uint8_t,16>;
constexpr unsigned char water=0xd1, fire=0xd2;
struct Sample {
    Id id{};
    unsigned char kind{}, map{}, phase{};
    int target{};
    float duration{}, first{}, second{};
    unsigned seq{};
    bool Same(const Sample& b) const {
        return kind==b.kind && map==b.map && id==b.id && target==b.target && duration==b.duration;
    }
    bool Valid() const {
        if (id==Id{} || map>3 || phase>(kind==fire && target==1 ? 5 : 3) || !(first>=0 && second>=0)) return false;
        if (kind==fire) return (target==0 || (target==1 && phase>=2)) && duration==0 && first<=86400 && second<=86400;
        return kind==water && target>=0 && target<8192 && duration>0 && duration<=86400 &&
               first<=duration && second<=duration;
    }
    bool On() const { return kind==water ? phase==1 || phase==2 : (phase&1)!=0; }
};
inline net::WorldEvent Encode(const Sample& s) {
    net::WorldEvent e{};
    e.kind=net::EventKind::world;
    e.flag=s.kind;
    e.guid=s.id;
    auto p=e.state.data();
    p[0]=1; p[1]=s.map; p[2]=s.phase;
    std::memcpy(p+4,&s.target,4);
    std::memcpy(p+8,&s.duration,4);
    std::memcpy(p+12,&s.first,4);
    std::memcpy(p+16,&s.second,4);
    std::memcpy(p+20,&s.seq,4);
    return e;
}
inline bool Decode(int player,int map,const net::WorldEvent& e,Sample& s) {
    auto p=e.state.data();
    if (player!=0 || e.kind!=net::EventKind::world || p[0]!=1 || p[1]!=map || p[3]) return false;
    s={e.guid,e.flag,p[1],p[2]};
    std::memcpy(&s.target,p+4,4);
    std::memcpy(&s.duration,p+8,4);
    std::memcpy(&s.first,p+12,4);
    std::memcpy(&s.second,p+16,4);
    std::memcpy(&s.seq,p+20,4);
    return s.Valid();
}
inline bool Newer(unsigned a,unsigned b) { return a!=b && a-b<0x80000000u; }
// Align elapsed time only inside an existing phase. To catch up across edges,
// finish the current ramp and let the engine issue its own transition.
inline void Align(Sample& local,const Sample& host) {
    if (!local.Same(host)) return;
    if (local.kind==water) {
        if (local.phase==1) local.first=host.phase==1 ? host.first : local.duration;
        if (local.phase==3) local.second=host.phase==3 ? host.second : local.duration;
    } else if (local.On() && host.On()) {
        if (std::abs(local.first-host.first)>0.35f) local.first=host.first;
        if (local.phase==host.phase && local.phase==(host.target==1 ? 5 : 3) && std::abs(local.second-host.second)>0.35f)
            local.second=host.second;
    }
}
bool FloodLoss(const void* point);
void Exposure(void* player,unsigned hp,unsigned long long now);
void Install();
void Tick(int map);
void Receive(int player,const net::WorldEvent& e);
}
