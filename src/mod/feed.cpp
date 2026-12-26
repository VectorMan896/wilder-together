#include "mod/feed.hpp"

#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>

#include "mod/game.hpp"
#include "mod/log.hpp"
#include "mod/worldlog.hpp"

namespace ds2coop::feed {

namespace {

using ShowFn = void(__fastcall*)(void** text);  // ShowInfoLogDirect (0x14BF770): the game's String* text
using FromCharsFn = void*(__fastcall*)(void** s, const char* chars, int length);
using ReleaseFn = void(__fastcall*)(void** s);

bool g_on = false, g_debug = false;
SRWLOCK g_lock = SRWLOCK_INIT;
std::deque<std::string> g_wait;  // under g_lock
constexpr std::size_t kWaitMax = 16, kTextMax = 120;

void Queue(const char* fmt, va_list ap) {
    char b[kTextMax + 1];
    std::vsnprintf(b, sizeof(b), fmt, ap);
    LOG("[feed] %s", b);
    if (!g_on) return;
    AcquireSRWLockExclusive(&g_lock);
    g_wait.emplace_back(b);
    while (g_wait.size() > kWaitMax) g_wait.pop_front();
    ReleaseSRWLockExclusive(&g_lock);
}

bool Show(const std::string& text) {
    const auto& a = game::Get();
    void* s = nullptr;
    __try {
        reinterpret_cast<FromCharsFn>(a.string_from_chars)(&s, text.c_str(), static_cast<int>(text.size()));
        reinterpret_cast<ShowFn>(a.info_log_show)(&s);  // copies the text (string_assign) into its ring
        reinterpret_cast<ReleaseFn>(a.string_release)(&s);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}  // namespace

bool Install(bool on, bool debug) {
    const auto& a = game::Get();
    if (!on) {
        LOG("[feed] off (feed=0): co-op messages only in the log");
        return false;
    }
    if (!a.info_log_show || !a.string_from_chars || !a.string_release) {
        LOG("[feed] an address is missing: co-op messages only in the log");
        return false;
    }
    g_on = true, g_debug = debug;
    LOG("[feed] on: co-op messages in the game's info log at the left of the screen%s",
        debug ? ", with test lines (feed_debug=1)" : "");
    return true;
}

void Post(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    Queue(fmt, ap);
    va_end(ap);
}

void Debug(const char* fmt, ...) {
    if (!g_debug) return;
    va_list ap;
    va_start(ap, fmt);
    Queue(fmt, ap);
    va_end(ap);
}

void Tick(bool in_world) {
    if (!g_on || !in_world) return;
    for (int i = 0; i < 2; ++i) {  // a few a frame: the game sorts them by time, all show
        std::string t;
        AcquireSRWLockExclusive(&g_lock);
        if (!g_wait.empty()) t = std::move(g_wait.front()), g_wait.pop_front();
        ReleaseSRWLockExclusive(&g_lock);
        if (t.empty()) return;
        const worldlog::OwnLine own;  // the feed watch marks this line "(ours)"
        if (!Show(t)) {
            g_on = false;
            LOG("[feed] FAULT in the game's ShowInfoLogDirect: the feed is off for this game run");
            return;
        }
    }
}

}  // namespace ds2coop::feed
