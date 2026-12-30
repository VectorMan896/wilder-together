#include "mod/slidemotion.hpp"
#include <windows.h>
#include <atomic>
#include <mutex>
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/selfcheck.hpp"
#include "mod/session.hpp"

namespace ds2coop::slides {
namespace {
using Ptr=unsigned char*;
using Time=unsigned long long;
struct Track {
    Event e{};
    Time when{},sent{},applied{},released{};
    unsigned seq{};
};
struct State {
    int map=-1, player=-1;
    unsigned connection{};
    Track tracks[48]{};
    Time rocks{},next{};
    double sources[2][3]{};
};
State state;
std::mutex mutex;
std::atomic<int> active{-1};
bool installed{};
unsigned serial{};
void (*step)(Ptr,float);

template<class T> bool Read(Ptr p,int offset,T& value) {
    return p && game::ReadMemory(p+offset,&value,sizeof(value));
}

Track* Match(const Event& e,Time now,bool add) {
    Track* empty=nullptr;
    for (auto& t:state.tracks) {
        if (t.when && Same(t.e,e)) return &t;
        if (!empty && (!t.when || now>t.when+2000)) empty=&t;
    }
    if (!add || !empty) return nullptr;
    *empty={};
    return empty;
}

void Sample(Ptr mover,int map) {
    Ptr info{},group{},data{},def{},asset{},extra{},entity{},body{};
    Event e{};
    e.kind=net::EventKind::world;
    e.flag=flag;
    e.state[0]=static_cast<unsigned char>(map);
    e.state[3]=1;
    unsigned char initialized{},enabled{},pending{};
    if (!Read(mover,0x68,initialized) || initialized!=1 || !Read(mover,0x210,enabled) || enabled!=1 ||
        !Read(mover,0x1a8,pending) || pending>1) return;
    unsigned identifier{};
    if (!Read(mover,0x60,info) || !Read(info,0x58,group) || !Read(group,0x20,data) ||
        !Read(data,0x78,def) || !Read(def,0x28,asset) || !Read(asset,0x70,extra) ||
        !Read(extra,0x3b,e.state[1]) || !Read(def,0x24,e.state[2]) ||
        !Read(data,0xc0,identifier) || !Read(info,0x62,e.guid) ||
        !Read(mover,0x48,entity) || !Read(entity,0xe8,e.pos) || !Read(mover,0x128,body) ||
        !game::ReadMemory(mover+0x200,e.rot,12)) return;
    std::memcpy(e.state.data()+4,&identifier,4);
    // A native hit queued +1B0 for this tick. Never transmit angular data or a MsgDamage.
    if (pending) {
        if (!game::ReadMemory(mover+0x1b0,e.rot,12)) return;
        e.state[12]=1;
    }
    const bool moving=Valid(e,map);
    if (!moving && (pending || !(std::hypot(e.rot[0],e.rot[1],e.rot[2])<0.25f))) return;
    auto now=GetTickCount64();
    alignas(16) float velocity[4]{};
    {
        std::lock_guard guard(mutex);
        if (map!=state.map) return;
        if (!e.state[1] && (!state.rocks || now>state.rocks+1500 ||
            (Distance(e.pos,state.sources[0])>4 && Distance(e.pos,state.sources[1])>4))) return;
        if ((state.player==0 && !moving) || (state.player!=0 && pending)) return;
        auto* t=Match(e,now,state.player==0);
        if (!t) return;
        if (state.player==0) {
            if (t->e.state[12] && t->sent<t->when && now<=t->when+200) return;
            if (pending) {
                if (now<t->released+2000) return;
                t->released=now;
                LOG("[slide] host hit impulse key %02X%02X",e.guid[0],e.guid[1]);
            }
            t->when=now;
            t->e=e;
            return;
        }
        if (now>t->when+450 || t->applied>=t->when || Distance(e.pos,t->e.pos)>6) return;
        t->applied=now;
        if (t->e.state[12]) {
            if (now>t->when+200 || now<t->released+2000 || !CanRelease(e,t->e)) return;
            float impulse[8]{};
            if (!Read(mover,0x1b0,impulse)) return;
            for (float v:impulse) if (v!=0) return;
            std::memcpy(impulse,t->e.rot,12);
            const unsigned char one=1;
            if (!game::WriteMemory(mover+0x1b0,impulse,16)) return;
            if (!game::WriteMemory(mover+0x1a8,&one,1)) {
                float zero[4]{};
                game::WriteMemory(mover+0x1b0,zero,16);
                return;
            }
            t->released=now;
            LOG("[slide] staged hit impulse on matching key %02X%02X",e.guid[0],e.guid[1]);
            return;
        }
        if (!moving || !body) return;
        if (!Correction(e,t->e,velocity)) {
            if (std::hypot(e.rot[0]-t->e.rot[0],e.rot[1]-t->e.rot[1],e.rot[2]-t->e.rot[2])<=0.2)
                selfcheck::Auto(e.state[1]?"snow-motion":"rock-motion",true,"same moving body within 6 m and 0.2 m/s");
            return;
        }
    }
    // Same live wrapper, local world and handle as the speed clamp in this update.
    unsigned char invalid{};
    Ptr scene{},physics{};
    unsigned handle{};
    if (!Read(body,0x7b,invalid) || invalid || !Read(body,0x58,scene) ||
        !Read(scene,0x2b0,physics) || !physics || !Read(body,0x88,handle) || handle==~0u) return;
    using Set=void(*)(Ptr,unsigned*,const float*);
    reinterpret_cast<Set>(game::Get().slide_velocity)(physics+0x1c0,&handle,velocity);
    static std::atomic<unsigned> lines{};
    if (lines.fetch_add(1)<64)
        LOG("[slide] %s %08X key %02X%02X requested velocity %.2f %.2f %.2f",
            e.state[1]?"avalanche":"possible rock",identifier,e.guid[0],e.guid[1],velocity[0],velocity[1],velocity[2]);
}
void Step(Ptr mover,float dt) {
    int map=active.load();
    if (map>=0) Sample(mover,map);
    step(mover,dt);
}
} // namespace

void Install() {
    const auto& a=game::Get();
    installed=a.slide_step && a.slide_velocity && hooks::Create("slide physics",a.slide_step,Step,&step);
}
void Rocks(const double* a,const double* b) {
    if (!installed) return;
    std::lock_guard guard(mutex);
    state.rocks=GetTickCount64();
    std::memcpy(state.sources[0],a,24);
    std::memcpy(state.sources[1],b,24);
}
void Receive(int player,const Event& e) {
    if (!installed || player!=0) return;
    std::lock_guard guard(mutex);
    if (state.player<=0 || !Valid(e,state.map)) return;
    auto now=GetTickCount64();
    auto* t=Match(e,now,true);
    unsigned seq{};
    std::memcpy(&seq,e.state.data()+8,4);
    if (!t || (t->when && (seq==t->seq || seq-t->seq>=0x80000000u))) return;
    t->e=e;
    t->when=now;
    t->seq=seq;
}
void Tick(int map) {
    if (!installed) return;
    auto player=session::MyPlayer();
    auto connection=session::FloorConnection();
    if (player<0 || map<0 || map>3) map=-1;
    std::unique_lock guard(mutex);
    if (state.map!=map || player!=state.player || connection!=state.connection) {
        state=State{map,player,connection};
        active=map;
    }
    auto now=GetTickCount64();
    if (map<0 || player!=0 || now<state.next) return;
    Track* oldest=nullptr;
    for (auto& t:state.tracks) {
        if (!t.when || now>t.when+200) continue;
        if (t.e.state[12]) {
            if (t.sent<t.when) { oldest=&t; break; }
        } else if (now<=t.when+120 && now>=t.sent+125 && (!oldest || t.sent<oldest->sent)) oldest=&t;
    }
    if (!oldest) return;
    auto e=oldest->e;
    if (!oldest->sent)
        LOG("[slide] host %s key %02X%02X at %.1f %.1f %.1f",e.state[1]?"avalanche":"possible rock",
            e.guid[0],e.guid[1],e.pos[0],e.pos[1],e.pos[2]);
    oldest->sent=now;
    state.next=now+35;
    ++serial;
    std::memcpy(e.state.data()+8,&serial,4);
    guard.unlock();
    session::QueueEvent(e,e.state[12]?3:1);
}
}
