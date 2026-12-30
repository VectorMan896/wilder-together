#pragma once
#include <cstdint>
#include <vector>

// Decoy, BT, stealth and plain hologram devices (public #24, docs/re/decoy-sync.md): what yours project is told to the others, and
// theirs stands in your game too, to look at only. A MULE that notices yours is run by your game (enemies.cpp).
namespace ds2coop::decoys {
void Install();  // start-up, before game::EnableAll
void Tick(void* local_entity, unsigned long long now);  // game thread, each frame
struct Yours {
    std::uint16_t id = 0;
    std::uint64_t content = 0;  // its content id: what an enemy that noticed it remembers as the source
    double pos[3]{};
};
std::vector<Yours> YourHolograms();  // game thread: those that stand now
}  // namespace ds2coop::decoys
