#include "mod/offline.hpp"

#include <windows.h>

#include <intrin.h>

#include <atomic>
#include <cstdint>
#include <cstring>

#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"

namespace ds2coop::offline {
namespace {

using StartFn = void(__fastcall*)(void* login_manager, bool automatic);
using CanFn = bool(__fastcall*)();
StartFn g_start = nullptr;
CanFn g_can = nullptr;
std::atomic<int> g_lines{0};

void __fastcall StartDetour(void* mgr, bool automatic) {
    if (g_lines.fetch_add(1) >= 20) return;
    std::uint8_t state = 0;
    game::ReadMemory(static_cast<const char*>(mgr) + 8, &state, 1);
    LOG("[offline] the game's online sign-in stopped (argument %d, its state %u)", automatic ? 1 : 0, state);
}

bool __fastcall CanDetour() { return false; }

// Every localized text the game shows is copied out here (resource: +0x20 chars, +0x28 u16 length).
using TextFn = void**(__fastcall*)(void* resource, void** out);
using FromCharsFn = void*(__fastcall*)(void** s, const char* chars, int length);
using AssignFn = void*(__fastcall*)(void* dst, void* const* src);
using ReleaseFn = void(__fastcall*)(void** s);
TextFn g_text = nullptr;
std::atomic<int> g_label_lines{0};
constexpr char kLabel[] = "<color name=orange>Wilder Together</color>";

bool SaysOffline(const char* text, int n) {
    for (int i = 0; i + 7 <= n; ++i)
        if (!_strnicmp(text + i, "offline", 7)) return true;
    return false;
}

void** __fastcall TextDetour(void* resource, void** out) {
    void** const r = g_text(resource, out);
    const auto* res = static_cast<const char*>(resource);
    const int n = *reinterpret_cast<const std::uint16_t*>(res + 0x28);
    const char* text = *reinterpret_cast<const char* const*>(res + 0x20);
    if (n < 7 || n > 60 || !text || !SaysOffline(text, n)) return r;
    if (g_label_lines.fetch_add(1) < 30)
        LOG("[offline] the game shows \"%.*s\" (asked from exe+0x%llX)%s", n, text,
            static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(_ReturnAddress()) -
                                            reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr))),
            n == 7 ? ": Wilder Together instead" : "");
    if (n != 7) return r;
    const auto& a = game::Get();
    void* s = nullptr;
    reinterpret_cast<FromCharsFn>(a.string_from_chars)(&s, kLabel, sizeof(kLabel) - 1);
    reinterpret_cast<AssignFn>(a.string_assign)(out, &s);
    reinterpret_cast<ReleaseFn>(a.string_release)(&s);
    return r;
}

}  // namespace

void Install(bool on) {
    if (!on) {
        LOG("[offline] block_online=0: the game's online system is left alone");
        return;
    }
    const auto& a = game::Get();
    const bool start = a.online_sign_in && hooks::CreateRaw("online_sign_in", a.online_sign_in,
                                                            reinterpret_cast<void*>(&StartDetour), reinterpret_cast<void**>(&g_start));
    const bool can = a.online_can_sign_in && hooks::CreateRaw("online_can_sign_in", a.online_can_sign_in,
                                                              reinterpret_cast<void*>(&CanDetour), reinterpret_cast<void**>(&g_can));
    const bool label = a.localized_text && a.string_from_chars && a.string_assign && a.string_release &&
                       hooks::Create("localized_text", reinterpret_cast<TextFn>(a.localized_text), &TextDetour, &g_text);
    LOG("[offline] the game's online system is blocked: sign-in %s, menu check %s, the Offline label %s",
        start ? "stopped" : "NOT hooked", can ? "answers no" : "NOT hooked", label ? "says Wilder Together" : "NOT hooked");
}

}  // namespace ds2coop::offline
