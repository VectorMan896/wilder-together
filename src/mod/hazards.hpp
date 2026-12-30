#pragma once
#include "mod/hazard_rules.hpp"
namespace ds2coop::hazards {
bool Listening();
void Heard(unsigned event,std::uint64_t object,const Point& pos,Ms placed);
void Tick(bool ready,const double* xyz,bool avalanche,Ms now);
void Receive(int player,const net::WorldEvent& event,Ms now);
}
