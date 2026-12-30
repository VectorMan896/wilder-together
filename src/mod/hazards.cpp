#include "mod/hazards.hpp"
#include "mod/nativehaz.hpp"
#include "mod/slidemotion.hpp"
#include <windows.h>
#include <atomic>
#include <mutex>
#include <string>
#include "mod/feed.hpp"
#include "mod/log.hpp"
#include "mod/powerfx.hpp"
#include "mod/selfcheck.hpp"
#include "mod/session.hpp"
#include "mod/weather.hpp"

namespace ds2coop::hazards {
namespace {
struct Sample { unsigned kind{}; std::uint64_t object{}; Point pos{}; Ms when{}; bool located{}; };
std::array<Sample,32> inbox{};
size_t count{};
std::mutex lock;
std::atomic<bool> listening{};
thread_local bool replaying=false;
struct State {
    int map=-1;
    Point me{};
    Gate local, audible;
    std::array<Ms,16> nextSend{},nextHear{};
    Sample rolling{};
    bool snow{};
    FloodWatch flood;
    // Whether both games have it: yours and theirs of one kind, by group.
    struct Side { Point at{}; Ms when{}; const char* test{}; const char* label{}; };
    std::array<Side,16> mine{},theirs{};
};
State state;

constexpr Ms kBothMs=30000;
constexpr double kBothMetres=100;
void Both(unsigned group,Ms now) {
    auto& a=state.mine[group];
    auto& b=state.theirs[group];
    if (!b.when) return;
    const bool same=a.when && Distance(a.at,b.at)<kBothMetres && (a.when>b.when?a.when-b.when:b.when-a.when)<kBothMs;
    if (!same && now-b.when<kBothMs) return;
    selfcheck::Auto((std::string(b.test)+"-same").c_str(),same,"%s of another player, %.0f m from you: %s",b.label,Distance(state.me,b.at),same?"here too":"not here");
    b={};
}

void Report(const Rule& rule,const Point& p,Ms now) {
    if (!state.flood.Real(rule.kind,now)) return;
    if (Valid(p) && Distance(state.me,p)<=450) state.mine[rule.group()]={p,now,rule.test,rule.label},Both(rule.group(),now);
    if (!Valid(p) || Distance(state.me,p)>450 || now<state.nextSend[rule.group()] || !state.local.Allow(rule,p,now)) return;
    state.nextSend[rule.group()]=now+1000;
    session::QueueEvent(Pack(rule.kind,static_cast<unsigned char>(state.map),p));
    state.audible.Allow(rule,p,now);
    LOG("[hazard] local %s map %d at %.1f %.1f %.1f",rule.label,state.map,p[0],p[1],p[2]);
}
}
bool Listening() { return listening.load(std::memory_order_relaxed); }
void Heard(unsigned event,std::uint64_t object,const Point& pos,Ms placed) {
    if (replaying || !Listening()) return;
    const auto* r=Event(event);
    if (!r) return;
    const auto now=GetTickCount64();
    const bool located=placed && now>=placed && now-placed<=1500 && Valid(pos);
    if (!located && r->positioned) return;
    std::lock_guard guard(lock);
    if (count<inbox.size()) inbox[count++]={r->kind,object,pos,now,located};
}

void Tick(bool ready,const double* xyz,bool avalanche,Ms now) {
    const int map=ready && session::PartnerConnected() && !session::Replaying()?weather::ActiveMap():-1;
    nativehaz::Tick(map);
    slides::Tick(map);
    const bool active=map>=0 && map<=3;
    if (!active && state.map<0) return;
    std::array<Sample,32> samples;
    size_t n=0;
    {
        std::lock_guard guard(lock);
        if (state.map!=map || !active) {
            state={};
            state.map=active?map:-1;
            listening=active;
        } else {
            n=count;
            std::copy_n(inbox.begin(),n,samples.begin());
        }
        count=0;
    }
    if (!active) return;
    std::copy_n(xyz,3,state.me.begin());
    if (!Valid(state.me)) return;
    if (avalanche && !state.snow) {
        if (auto* r=Find(1)) Report(*r,state.me,now);
    }
    state.snow=avalanche;
    for (unsigned g=0;g<state.theirs.size();++g) Both(g,now);
    for (size_t i=0;i<n;++i) {
        auto s=samples[i];
        if (now>s.when+1000) continue;
        const auto* r=Find(s.kind);
        if (!r) continue;
        if (!s.located) s.pos=state.me;
        if (s.kind==2 || s.kind==3) {
            auto prior=state.rolling;
            state.rolling=s;
            if (!prior.object || prior.object==s.object || s.when<prior.when || s.when-prior.when>1500 ||
                Distance(prior.pos,s.pos)>35) continue;
            slides::Rocks(prior.pos.data(),s.pos.data());
            r=Find(2);
            if (!r) continue;
        }
        Report(*r,s.pos,now);
    }
}
void Receive(int player,const net::WorldEvent& e,Ms now) {
    if (state.map<0 || player<0 || player>=session::kMaxPlayers || player==session::MyPlayer() ||
        !session::PlayerConnected(player)) return;
    Point p;
    const auto* r=Decode(e,state.map,p);
    if (!r || !Valid(state.me)) return;
    double distance=Distance(state.me,p);
    if (distance<90) state.theirs[r->group()]={p,now,r->test,r->label},Both(r->group(),now);  // close enough that this game has it loaded
    if (distance>450 || now<state.nextHear[r->group()] || !state.audible.Allow(*r,p,now)) return;
    state.nextHear[r->group()]=now+1500;
    feed::Post("%s near %s (~%.0f m from you)",r->label,session::DisplayName(player).c_str(),distance);
    replaying=true;
    if (distance<90) abilities::fx::HazardSound(r->sound,p.data(),distance,now);
    replaying=false;
    LOG("[hazard] peer %d %s map %d at %.1f %.1f %.1f distance %.1f",player,r->label,state.map,p[0],p[1],p[2],distance);
    if (distance<90) selfcheck::Ask(r->test,"Did you hear %s and see the matching event here?",r->label);
}
}
