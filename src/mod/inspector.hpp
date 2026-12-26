#pragma once

namespace ds2coop::inspector {

// The game thread alone resolves and samples objects. The overlay reads snapshots only.
void Tick(void* local, unsigned long long now);
void Mark();
void Draw(float wrap);

}  // namespace ds2coop::inspector
