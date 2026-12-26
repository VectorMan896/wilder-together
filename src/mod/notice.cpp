#include "mod/notice.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <deque>
#include <fstream>
#include <mutex>

#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/news.hpp"

namespace ds2coop::notice {
namespace {

using UpdateFn = void(__fastcall*)(void* controller, float dt);
using FromCharsFn = void*(__fastcall*)(void** s, const char* chars, int length);
using AssignFn = void*(__fastcall*)(void* dst, void* const* src);
using ReleaseFn = void(__fastcall*)(void** s);

UpdateFn g_update = nullptr;
bool g_hide = false;
std::atomic<bool> g_welcome{true};
std::mutex g_lock;
std::deque<std::string> g_wait;  // under g_lock
// The controller's update only (one call a frame):
bool g_open = false, g_news_read = false;
unsigned long long g_free_since = 0;
int g_error_lines = 0;
constexpr unsigned long long kFreeMs = 8000;
constexpr std::uint64_t kWalking = 1ull << 35;  // AllowPathRecord: on while the player walks, off in menus and scenes

bool SetText(char* field, const std::string& text) {
    const auto& a = game::Get();
    const char* chars = text.c_str();
    const int length = static_cast<int>(text.size());
    __try {
        void* s = nullptr;
        reinterpret_cast<FromCharsFn>(a.string_from_chars)(&s, chars, length);
        reinterpret_cast<AssignFn>(a.string_assign)(field, &s);
        reinterpret_cast<ReleaseFn>(a.string_release)(&s);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::string TextAt(const char* field) {
    const char* text = nullptr;
    std::int32_t length = 0;
    if (!game::ReadMemory(field, &text, 8) || !text || !game::ReadMemory(text - 8, &length, 4) || length <= 0) return {};
    std::string out(static_cast<std::size_t>(std::min(length, 300)), 0);
    return game::ReadMemory(text, out.data(), out.size()) ? out : std::string{};
}

std::wstring SeenPath() {
    wchar_t exe[MAX_PATH] = {};
    const std::wstring path(exe, GetModuleFileNameW(nullptr, exe, MAX_PATH));
    return path.substr(0, path.find_last_of(L"\\/") + 1) + L"ds2coop-news-seen.txt";
}

void QueueNews() {
    std::ifstream f(SeenPath(), std::ios::binary);
    const std::string seen((std::istreambuf_iterator<char>(f)), {});
    if (seen != kNews) Show(kNews);
}

bool Walking(unsigned long long now) {
    const game::GameState s = game::ReadGameState();
    if (!s.known || s.loading || s.cutscene || !(s.lo & kWalking)) g_free_since = 0;
    else if (!g_free_since) g_free_since = now;
    return g_free_since && now - g_free_since >= kFreeMs;
}

void __fastcall UpdateDetour(void* controller, float dt) {
    const auto& a = game::Get();
    char* c = static_cast<char*>(controller);
    if (!a.string_from_chars || !a.string_assign || !a.string_release) {  // the address scan is not there yet
        if (!g_hide) g_update(controller, dt);
        return;
    }
    if (g_open) {
        if (c[0x20]) return;
        g_open = false;
        LOG("[notice] the message was closed");
    }
    if (g_hide)
        for (int field : {0x10, 0x18})
            if (const std::string text = TextAt(c + field); !text.empty()) {
                if (g_error_lines++ < 20) LOG("[notice] a network error of the game is not shown: \"%s\"", text.c_str());
                SetText(c + field, "");
                c[field == 0x10 ? 0x20 : 0x21] = 0;
            }
    if (g_welcome && !g_news_read) g_news_read = true, QueueNews();
    std::string next;
    {
        std::lock_guard<std::mutex> l(g_lock);
        if (!g_welcome) std::erase(g_wait, kNews);
        if (!g_wait.empty()) next = g_wait.front();
    }
    const bool idle = TextAt(c + 0x10).empty() && TextAt(c + 0x18).empty();
    if (next.empty() || !idle || !Walking(GetTickCount64())) {
        if (!g_hide) g_update(controller, dt);
        return;
    }
    // Allowed now, no countdown, no toast instead: another dialog on the screen makes the game try again next frame.
    if (!SetText(c + 0x10, next)) return;
    const char allowed = c[0x24], quiet = c[0x22];
    c[0x24] = c[0x22] = 1;
    *reinterpret_cast<float*>(c + 0x28) = 0;
    g_update(controller, dt);
    c[0x24] = allowed, c[0x22] = quiet;
    if (!c[0x20]) {
        SetText(c + 0x10, "");
        return;
    }
    g_open = true;
    {
        std::lock_guard<std::mutex> l(g_lock);
        g_wait.pop_front();
    }
    if (next == kNews) std::ofstream(SeenPath(), std::ios::binary | std::ios::trunc) << kNews;
    LOG("[notice] a message of %zu characters is in the game's dialog", next.size());
}

}  // namespace

void Install(bool hide_errors, bool welcome) {
    g_hide = hide_errors;
    g_welcome = welcome;
    for (const char* name : {"string_from_chars", "string_assign", "string_release"}) game::ResolveOne(name);
    void* const target = game::ResolveOne("network_error_update") ? game::Get().network_error_update : nullptr;
    const bool ok = target && hooks::Create("network_error_update", reinterpret_cast<UpdateFn>(target), &UpdateDetour, &g_update) &&
                    hooks::EnableOne("network_error_update", target);
    LOG("[notice] the game's error dialog: %s%s", ok ? "ours to use" : "NOT hooked",
        ok && hide_errors ? ", its own network errors hidden" : "");
}

void SetWelcome(bool on) { g_welcome = on; }

void Show(const std::string& text) {
    std::lock_guard<std::mutex> l(g_lock);
    if (g_wait.size() < 4) g_wait.push_back(text);
}

}  // namespace ds2coop::notice
