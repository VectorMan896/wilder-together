#pragma once
// Function hooks (MinHook). Install hooks from the start-up thread, after game::Resolve.
#include "MinHook.h"

namespace ds2coop::hooks {

bool Init();
void Shutdown();  // disables and removes every hook

// Detours `target` to `detour`; *original gets the trampoline that calls the real function. Logged.
bool CreateRaw(const char* name, void* target, void* detour, void** original);
template <class F>
bool Create(const char* name, void* target, F* detour, F** original) {
    return CreateRaw(name, target, reinterpret_cast<void*>(detour), reinterpret_cast<void**>(original));
}
bool EnableAll();
// A hook made after EnableAll (CreateRaw first): turned on now. Logged.
bool EnableOne(const char* name, void* target);

}  // namespace ds2coop::hooks
