#pragma once
// Whom the giant BT goes for (public #50, docs/re/boss-sync.md section 14). Its AI, its aim and what it spits ask the game for content id
// 0, the player of this game, so each game's boss only ever saw its own player. Here those questions get a partner's body instead.
#include <cstdint>

namespace ds2coop::bossaim {

struct Aim {
    void* body = nullptr;           // the entity it goes for instead of you
    double pos[3] = {};
    const char* gesture = nullptr;  // the boss's DSNpcGestureComponent
    const char* ai = nullptr;       // the boss's DSAIIndividual
};
void Set(const Aim* aim);  // game thread, every frame; nullptr: the game's own choice, you
// Any thread, from the object_of_id hook (swarmtargets.cpp): what the game answered, or the body's when the boss asks.
char* Answer(char* own, const std::uint64_t* id, const void* caller);
unsigned Answers();  // how many times it was given a body, and how many of those were for something it spits
unsigned Shots();

}  // namespace ds2coop::bossaim
