#pragma once

namespace ds2coop::combatprobe {
void Install();
void Tick(void* entity, unsigned long long now);
void Melee(const char* move, void* state);
}
