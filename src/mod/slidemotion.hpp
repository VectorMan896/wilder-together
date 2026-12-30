#pragma once
#include <cmath>
#include <cstring>
#include "net/events.hpp"

namespace ds2coop::slides {
constexpr unsigned char flag=0xd3;
using Event=net::WorldEvent;
inline bool Valid(const Event& e,int map) {
    if (e.kind!=net::EventKind::world || e.flag!=flag || e.guid==decltype(e.guid){} ||
        map<0 || map>3 || e.state[0]!=map || e.state[1]>1 ||
        (!e.state[1] && (e.state[2]<2 || e.state[2]>5)) || e.state[3]!=1) return false;
    for (auto x:e.pos) if (!(std::abs(x)<1e6)) return false;
    for (int i=3;i<9;++i) if (e.rot[i]!=0) return false;
    for (int i=13;i<24;++i) if (e.state[i]) return false;
    if (e.state[12]>1) return false;
    auto speed=std::hypot(e.rot[0],e.rot[1],e.rot[2]);
    if (e.state[12]) return speed>=0.5f && speed<=10;
    return speed>=0.5f && speed<=60;
}
inline bool Same(const Event& a,const Event& b) {
    return a.guid==b.guid && !std::memcmp(a.state.data(),b.state.data(),8);
}
inline double Distance(const double* a,const double* b) {
    return std::hypot(a[0]-b[0],a[1]-b[1],a[2]-b[2]);
}
inline bool CanRelease(const Event& local,const Event& host) {
    return host.state[12]==1 && !local.state[12] && Same(local,host) &&
           Distance(local.pos,host.pos)<=2 &&
           std::hypot(local.rot[0],local.rot[1],local.rot[2])<0.25f;
}
// No warps, starts from rest, direction reversals or arbitrary peer impulses.
inline bool Correction(const Event& local,const Event& host,float* out) {
    if (local.state[12] || host.state[12] || !Same(local,host) || Distance(local.pos,host.pos)>6) return false;
    float dot=0,delta=0;
    for (int i=0;i<3;++i) {
        dot+=local.rot[i]*host.rot[i];
        auto d=host.rot[i]-local.rot[i];
        delta+=d*d;
    }
    if (!(dot>0 && delta>0.04f && delta<=100)) return false;
    float gain=delta>16 ? 2/std::sqrt(delta) : 0.5f;
    for (int i=0;i<3;++i) out[i]=local.rot[i]+gain*(host.rot[i]-local.rot[i]);
    out[3]=out[2];
    return true;
}
void Install();
void Tick(int map);
void Rocks(const double* a,const double* b);
void Receive(int player,const Event& e);
}
