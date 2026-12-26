#pragma once
namespace ds2coop::storage {
// The menu move check serializes shared withdrawals through the host (issue #29).
void Install();
bool WasCarried(const void* record);
// Track previously carried cargo for unshared posts.
void Tick(void* local_entity, unsigned long long now_ms);
}  // namespace ds2coop::storage
