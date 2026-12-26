#include "mod/hooks.hpp"

#include "mod/log.hpp"

namespace ds2coop::hooks {

namespace {
bool g_init = false;
}

bool Init() {
    if (g_init) return true;
    const MH_STATUS s = MH_Initialize();
    if (s != MH_OK) {
        LOG("[hooks] MinHook did not start: %s", MH_StatusToString(s));
        return false;
    }
    g_init = true;
    return true;
}

void Shutdown() {
    if (!g_init) return;
    MH_DisableHook(MH_ALL_HOOKS);
    MH_Uninitialize();
    g_init = false;
}

bool CreateRaw(const char* name, void* target, void* detour, void** original) {
    if (!g_init || !target) {
        LOG("[hooks] %s: not hooked (%s)", name, g_init ? "no address" : "hooks not started");
        return false;
    }
    const MH_STATUS s = MH_CreateHook(target, detour, original);
    LOG("[hooks] %s at %p: %s", name, target, s == MH_OK ? "ok" : MH_StatusToString(s));
    return s == MH_OK;
}

bool EnableAll() {
    if (!g_init) return false;
    const MH_STATUS s = MH_EnableHook(MH_ALL_HOOKS);
    if (s != MH_OK) LOG("[hooks] enabling failed: %s", MH_StatusToString(s));
    return s == MH_OK;
}

bool EnableOne(const char* name, void* target) {
    if (!g_init) return false;
    const MH_STATUS s = MH_EnableHook(target);
    LOG("[hooks] %s enabled late: %s", name, s == MH_OK ? "ok" : MH_StatusToString(s));
    return s == MH_OK;
}

}  // namespace ds2coop::hooks
