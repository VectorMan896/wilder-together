#pragma once
#include <array>
#include <cmath>
#include <cstdint>

namespace ds2coop::rescue {
using Ms=std::uint64_t;
inline constexpr Ms kWindowMs=30000,kHelpMs=3000;
inline constexpr double kReachMetres=100;  // farther: nobody gets there in time
struct Peer {
    bool eligible=false;
    double metres=-1;
};
enum class Phase { clear, waiting, inRange, opportunity, expired, blocked };
inline const char* Name(Phase p) {
    switch (p) {
    case Phase::waiting: return "waiting";
    case Phase::inRange: return "helper in range";
    case Phase::opportunity: return "helped long enough";
    case Phase::expired: return "expired";
    case Phase::blocked: return "the game goes on";
    default: return "clear";
    }
}
struct Trial {
    Phase phase=Phase::clear;
    Ms start=0,last=0,since=0;
    int helper=-1;
    void Update(Ms now,bool faint,bool blocked,const std::array<Peer,4>& peers) {
        if (!faint) { *this={}; return; }
        if (phase==Phase::clear) start=now;
        if (blocked || now<last || phase==Phase::blocked) {
            phase=Phase::blocked;
            helper=-1;
            return;
        }
        if (phase==Phase::opportunity || phase==Phase::expired) return;
        if (now-start>=kWindowMs) { phase=Phase::expired; helper=-1; return; }
        auto valid=[&](int i) {
            auto p=peers[i];
            return p.eligible && std::isfinite(p.metres) && p.metres>=0 && p.metres<=2.5;
        };
        if (helper<0 || !valid(helper) || now-last>250) {
            helper=-1;
            since=now;
            for (int i=0;i<4;++i)
                if (valid(i) && (helper<0 || peers[i].metres<peers[helper].metres)) helper=i;
        }
        last=now;
        phase=helper<0 ? Phase::waiting : now-since>=kHelpMs ? Phase::opportunity : Phase::inRange;
    }
};
// What the knocked-out player's game is told (rescue.cpp).
enum class Order { letGo, hold, getUp };
inline Order OrderFor(const Trial& t,const std::array<Peer,4>& peers,bool refused) {
    if (refused) return Order::letGo;
    if (t.phase==Phase::opportunity) return Order::getUp;
    if (t.phase!=Phase::waiting && t.phase!=Phase::inRange) return Order::letGo;
    for (const auto& p : peers)
        if (p.eligible && std::isfinite(p.metres) && p.metres>=0 && p.metres<=kReachMetres) return Order::hold;
    return Order::letGo;
}
}
