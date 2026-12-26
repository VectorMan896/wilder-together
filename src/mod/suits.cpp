#include "mod/suits.hpp"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <mutex>

#include "mod/game.hpp"
#include "mod/log.hpp"

namespace ds2coop::suits {
namespace {

// EDSPlayerModelType (docs/reverse-engineering.md, "The partner's suit and costume"); 9 = none.
const char* const kNames[] = {"Suit", "Porter", "Private room", "Skeleton only", "Apathetic", "Naked", "Jacket",
                              "Naked top", "Dead-body bag"};
constexpr int kNone = 9;

std::mutex g_lock;  // everything below
std::vector<Suit> g_available;
int g_current = -1;
int g_request = -1;
std::string g_note;

template <class T>
T Rd(const void* base, std::size_t off) {
    T v{};
    game::ReadMemory(static_cast<const char*>(base) + off, &v, sizeof(v));
    return v;
}

bool WriteByte(void* at, std::uint8_t v) {
    __try {
        *static_cast<volatile std::uint8_t*>(at) = v;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}  // namespace

std::vector<Suit> Available() {
    std::lock_guard<std::mutex> l(g_lock);
    return g_available;
}
int Current() {
    std::lock_guard<std::mutex> l(g_lock);
    return g_current;
}
void Request(int type) {
    std::lock_guard<std::mutex> l(g_lock);
    g_request = type;
}
std::string LastNote() {
    std::lock_guard<std::mutex> l(g_lock);
    return g_note;
}

void Tick(void* local_entity) {
    static ULONGLONG s_read_ms = 0;
    static int s_logged = -2;
    int request;
    {
        std::lock_guard<std::mutex> l(g_lock);
        request = g_request, g_request = -1;
    }
    char* sc = local_entity ? Rd<char*>(local_entity, 0x5700) : nullptr;
    if (!sc) {
        std::lock_guard<std::mutex> l(g_lock);
        g_available.clear(), g_current = -1;
        return;
    }
    const ULONGLONG now = GetTickCount64();
    if (request >= 0 || now - s_read_ms >= 1000) {
        s_read_ms = now;
        // The suit table: component +0x30 resource, +0x20 count / +0x28 entries of 0x20 (+0x08 type).
        std::vector<Suit> list;
        const char* table = Rd<const char*>(sc, 0x30);
        const auto n = table ? Rd<std::int32_t>(table, 0x20) : 0;
        const char* defs = table ? Rd<const char*>(table, 0x28) : nullptr;
        for (std::int32_t i = 0; defs && i < n && i < 64; ++i) {
            const int type = Rd<std::uint8_t>(defs, std::size_t(i) * 0x20 + 8);
            if (type < kNone) list.push_back({type, kNames[type]});
        }
        const int current = Rd<std::uint8_t>(sc, 0x6C);
        if (current != s_logged) {
            s_logged = current;
            LOG("[suits] you wear suit %d (%s); your suit table has %d entries", current,
                current < kNone ? kNames[current] : "none", int(list.size()));
        }
        std::lock_guard<std::mutex> l(g_lock);
        g_available = std::move(list);
        g_current = current < kNone ? current : -1;
    }
    if (request < 0 || request >= kNone) return;
    const int forced = Rd<std::uint8_t>(sc, 0x6E);
    char note[160];
    if (forced != kNone) {
        std::snprintf(note, sizeof(note), "The game is holding you in suit %d (%s) now: try again later.", forced,
                      forced < kNone ? kNames[forced] : "?");
    } else if (!WriteByte(sc + 0x70, std::uint8_t(request))) {
        std::snprintf(note, sizeof(note), "Suit change: could not ask the game.");
    } else {
        std::snprintf(note, sizeof(note), "Asked for suit %d (%s): the game loads it in a moment.", request, kNames[request]);
    }
    LOG("[suits] %s", note);
    std::lock_guard<std::mutex> l(g_lock);
    g_note = note;
}

}  // namespace ds2coop::suits
