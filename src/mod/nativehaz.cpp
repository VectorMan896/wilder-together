#include "mod/nativehaz.hpp"
#include <windows.h>
#include <intrin.h>
#include <mutex>
#include <atomic>
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/selfcheck.hpp"
#include "mod/session.hpp"

namespace ds2coop::nativehaz {
namespace {
using Ptr=unsigned char*;
using Time=unsigned long long;
constexpr int limit=128;
struct Record {
    Sample value{};
    Time seen{}, sent{};
    unsigned lastPhase=4;
    bool applied{};
    Time mismatch{};
};
struct World {
    int map=-1, player=-1;
    unsigned connection{};
    Record rows[limit]{};
    Time next{};
    unsigned cursor{};
};
World world;
std::mutex mutex;
bool installed{};
unsigned sequence{};

Record* Find(const Sample& s,Time now,bool add) {
    Record* empty=nullptr;
    for (auto& r:world.rows) {
        if (r.seen && r.value.Same(s)) return &r;
        if (!empty && (!r.seen || now>r.seen+6000)) empty=&r;
    }
    if (!add || !empty) return nullptr;
    *empty={};
    return empty;
}

struct Gate { Ptr control; void* caller; unsigned char result; };
struct Scope {
    Gate gates[limit*2];
    int count=0;
    void Add(Ptr control,void* caller,unsigned char result) {
        if (control && caller) gates[count++]={control,caller,result};
    }
};
thread_local Scope* current=nullptr;
bool (*fact)(Ptr);
unsigned char (*cycle)(Ptr);
void (*waterStep)(Ptr,float);
void (*fireStep)(Ptr);
void (*wear)(Ptr,float,unsigned char);
std::atomic<bool> hosting{};
struct Loss { Ptr point{}; Time when{}; };
Loss losses[64]{};
unsigned nextLoss{};
void Wear(Ptr point,float delta,unsigned char reason) {
    const bool flood=hosting.load() && reason==2 && delta<0 &&
                     _ReturnAddress()==game::Get().flood_wear_return;
    float old{},now{};
    const bool seen=flood && game::ReadMemory(point+0x218,&old,4);
    wear(point,delta,reason);
    if (seen && game::ReadMemory(point+0x218,&now,4) && now>0 && now<old) {
        std::lock_guard guard(mutex);
        losses[nextLoss++%64]={point,GetTickCount64()};
        LOG("[nativehaz] flood damage %.2f -> %.2f",old,now);
    }
}
unsigned char Override(Ptr control,void* caller,unsigned char local) {
    if (!current) return local;
    const Gate* hit=nullptr;
    for (int i=0;i<current->count;++i) {
        auto& g=current->gates[i];
        if (g.control!=control || g.caller!=caller) continue;
        if (hit) return local;
        hit=&g;
    }
    return hit ? hit->result : local;
}

bool Condition(Ptr control) {
    return Override(control,_ReturnAddress(),fact(control))!=0;
}
unsigned char Cycle(Ptr control) {
    return Override(control,_ReturnAddress(),cycle(control));
}

template<class T> bool Read(Ptr p,int offset,T& value) {
    return p && game::ReadMemory(p+offset,&value,sizeof(value));
}
bool Supported(Ptr control,void* expected) {
    Ptr table{},method{};
    return Read(control,0,table) && Read(table,0x20,method) && expected && method==expected;
}
bool Row(Ptr p,Sample& s,Ptr& primary,Ptr& secondary) {
    Ptr resource{};
    unsigned char type{},other{};
    if (!Read(p,0,type)) return false;
    if (s.kind==water) {
        if (type!=1 || !Read(p,0x20,resource) || !Read(resource,0x30,primary) ||
            !Read(p,1,s.phase) || !Read(p,4,s.target) || !Read(p,8,s.duration) ||
            !Read(p,0x14,s.first) || !Read(p,0x18,s.second)) return false;
    } else {
        if (type>1 || !Read(p,0x88,resource) || !Read(resource,0x80,primary) ||
            !Read(resource,type==1 ? 0xa0 : 0x90,secondary) || !Read(p,3,s.phase) || s.phase>1 ||
            !Read(p,type==1 ? 2 : 5,other) || other>2 || !Read(p,0xc,s.first) || !Read(p,0x1c,s.second)) return false;
        s.target=type;
        if (type==1 && (!cycle || !Supported(secondary,game::Get().fire_cycle))) return false;
        if (type==0 && other>1) return false;
        s.phase|=static_cast<unsigned char>(other<<1);
    }
    return Read(resource,0x10,s.id) && s.Valid() &&
           ((s.kind==fire && !primary && s.On()) || Supported(primary,game::Get().hazard_condition));
}

void Visit(Ptr system,unsigned char kind,Scope* before) {
    const auto& a=game::Get();
    std::lock_guard guard(mutex);
    if (world.map<0) return;
    if (before && world.player==0) return;  // host observes the completed step
    if (!before && world.player!=0) return;  // guests align before the step
    const auto now=GetTickCount64();
    int count{};
    Ptr rows{};
    int offset=kind==water ? 0x18 : 0x410;
    if (!Read(system,offset,count) || count<=0 || count>limit || !Read(system,offset+8,rows) || !rows) return;
    for (int i=0;i<count;++i) {
        Ptr p=rows+i*(kind==water ? 0x28 : 0x90);
        Sample local{{},kind,static_cast<unsigned char>(world.map)};
        Ptr main{},second{};
        if (!Row(p,local,main,second)) continue;
        auto* r=Find(local,now,!before);
        if (!r) continue;
        if (!before) {
            r->seen=now;
            r->value=local;
            continue;
        }
        if (now>r->seen+3000) continue;
        auto& host=r->value;
        before->Add(main,kind==water?a.water_return:a.fire_start_return,host.On());
        if (kind==fire && local.target==1)
            before->Add(second,a.fire_cycle_return,static_cast<unsigned char>(host.phase>>1));
        else if (kind==fire && Supported(second,a.hazard_condition))
            before->Add(second,a.fire_second_return,(host.phase&2)!=0);
        if (r->applied) continue;
        r->applied=true;
        auto desired=local;
        Align(desired,host);
        bool ok=true;
        if (desired.first!=local.first)
            ok=game::WriteMemory(p+(kind==water?0x14:0xc),&desired.first,4);
        if (desired.second!=local.second)
            ok=game::WriteMemory(p+(kind==water?0x18:0x1c),&desired.second,4) && ok;
        if (host.phase!=r->lastPhase || !ok) {
            LOG("[nativehaz] %s %02x%02x local %u %.2f/%.2f host %u %.2f/%.2f write %d",
                kind==water?"water":"fire",local.id[0],local.id[1],local.phase,local.first,local.second,
                host.phase,host.first,host.second,ok);
            r->lastPhase=host.phase;
        }
        // Compare before correction, never claim success for merely receiving a packet.
        const bool active=kind==water ? host.phase!=0 : host.On();
        const bool close=local.phase==host.phase && std::abs(host.first-local.first)<0.75f &&
                         std::abs(host.second-local.second)<0.75f;
        if (!active || close) r->mismatch=0;
        else if (!r->mismatch) r->mismatch=now;
        if (active && (close || now>r->mismatch+5000))
            selfcheck::Auto(kind==water?"water-clock":"fire-clock",close,
                            "active host phase %u, local %u, elapsed %.2f / %.2f",host.phase,local.phase,host.first,local.first);
    }
}
void Water(Ptr self,float dt) {
    Ptr system{};
    Read(static_cast<Ptr>(game::Get().water_manager),0,system);
    Scope scope;
    Visit(system,water,&scope);
    auto* previous=current;
    current=&scope;
    waterStep(self,dt);
    current=previous;
    Visit(system,water,nullptr);
}
void Fire(Ptr self) {
    Scope scope;
    Visit(self,fire,&scope);
    auto* previous=current;
    current=&scope;
    fireStep(self);
    current=previous;
    Visit(self,fire,nullptr);
}
} // namespace

bool FloodLoss(const void* point) {
    if (!hosting.load()) return false;
    std::lock_guard guard(mutex);
    for (auto& loss:losses) {
        if (loss.point!=point) continue;
        loss.point=nullptr;
        if (GetTickCount64()<=loss.when+5000) return true;
    }
    return false;
}

// Frame thread. Party already sends this player's actual health, including local damage.
void Exposure(void* player,unsigned hp,Time now) {
    if (!installed) return;
    static Time next{},last{};
    static void* previous{};
    static unsigned prior=255;
    static bool exposed{};
    if (!player || hp>100 || !session::PartnerConnected() || session::Replaying()) {
        previous=nullptr;
        return;
    }
    if (now<next) return;
    next=now+100;
    auto* c=static_cast<Ptr>(game::FindComponent(player,"DSReceiveWildfireDamageComponent"));
    float heat{},elapsed{};
    if (!Read(c,0x54,heat) || !Read(c,0x58,elapsed) || !std::isfinite(heat) || !std::isfinite(elapsed)) {
        previous=nullptr;
        return;
    }
    bool contact=heat>0;
    if (previous!=player) {
        prior=hp;
        exposed=false;
        last=0;
    }
    if (contact!=exposed || (contact && (hp<prior || now>=last+2000))) {
        LOG("[nativehaz] fire exposure %.3f elapsed %.3f HP %u -> %u",heat,elapsed,prior,hp);
        last=now;
    }
    if (contact && elapsed>0 && hp<prior)
        selfcheck::Auto("fire-contact",true,"HP fell %u to %u during native exposure",prior,hp);
    previous=player;
    exposed=contact;
    prior=hp;
}

void Install() {
    const auto& a=game::Get();
    if (!a.hazard_condition || !hooks::Create("hazard condition",a.hazard_condition,Condition,&fact)) return;
    const bool w=a.water_step && a.water_return && a.water_manager &&
        hooks::Create("water deformation",a.water_step,Water,&waterStep);
    const bool f=a.fire_step && a.fire_start_return && a.fire_second_return &&
        hooks::Create("fire spread",a.fire_step,Fire,&fireStep);
    if (f && a.fire_cycle && a.fire_cycle_return)
        hooks::Create("fire cycle",a.fire_cycle,Cycle,&cycle);
    if (w && a.native_wear && a.flood_wear_return)
        hooks::Create("flood durability",a.native_wear,Wear,&wear);
    installed=w || f;
    LOG("[nativehaz] water hook %d fire hook %d",w,f);
}
void Receive(int player,const net::WorldEvent& e) {
    if (!installed) return;
    std::lock_guard guard(mutex);
    Sample s;
    if (world.player<=0 || !Decode(player,world.map,e,s)) return;
    const auto now=GetTickCount64();
    auto* r=Find(s,now,true);
    if (!r || (r->seen && !Newer(s.seq,r->value.seq))) return;
    if (now>r->seen+3000 || r->value.phase!=s.phase) r->mismatch=0;
    r->seen=now;
    r->value=s;
    r->applied=false;
}
void Tick(int map) {
    if (!installed) return;
    const auto player=session::MyPlayer();
    const auto connection=session::FloorConnection();
    if (map<0 || map>3 || player<0) map=-1;
    const auto now=GetTickCount64();
    std::unique_lock guard(mutex);
    if (world.map!=map || world.player!=player || world.connection!=connection) {
        world=World{map,player,connection};
        for (auto& loss:losses) loss={};
        hosting=map>=0 && player==0;
    }
    if (map<0 || player!=0 || now<world.next) return;
    // Prefer transitions and active simulations. Bound traffic on maps with many dormant rows.
    for (int priority=0;priority<3;++priority) {
        for (unsigned i=0;i<limit;++i) {
            auto index=(world.cursor+i)%limit;
            auto& r=world.rows[index];
            if (!r.seen || now>r.seen+500) continue;
            auto s=r.value;
            bool active=s.kind==water ? s.phase!=0 : s.On();
            bool edge=r.lastPhase!=4 && r.lastPhase!=s.phase;
            if (priority!=(edge?0:active?1:2) || (!edge && now<r.sent+(active?400:2000))) continue;
            if (edge || (active && !r.sent))
                LOG("[nativehaz] host %s %02x%02x phase %u clocks %.2f/%.2f",
                    s.kind==water?"water":"fire",s.id[0],s.id[1],s.phase,s.first,s.second);
            r.sent=now;
            r.lastPhase=s.phase;
            world.cursor=index+1;
            world.next=now+50;
            s.seq=++sequence;
            guard.unlock();
            session::QueueEvent(Encode(s),2);
            return;
        }
    }
}
}
