#include "mod/characters.hpp"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>

#include "mod/game.hpp"
#include "mod/nativecast.hpp"
#include "mod/log.hpp"

namespace ds2coop::characters {
namespace {

// [player+0x30] = PlayerResource: +0x20 count, +0x28 entries of 0x18 bytes (PlayerCharacterEntry: +0x00 ID String,
// +0x08 Character, a StreamingRef_SpawnSetupConcrete: [ref] the object, its GUID at +0x10; +0x10 Condition).
// The current character: [player+0x148] -> object. The switch compares GUIDs and queues the change.
constexpr int kMax = 32;

struct Raw {
    std::string id;
    void* object = nullptr;
    unsigned char guid[16] = {};
};

std::mutex g_lock;  // everything below
std::vector<Entry> g_list;
std::vector<Raw> g_raw;
int g_request = -1;
std::string g_note;

bool Rd(const void* at, void* out, std::size_t n) { return game::ReadMemory(at, out, n); }

std::string GuidText(const unsigned char (&g)[16]) {
    char s[40];
    std::snprintf(s, sizeof(s), "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X", g[3], g[2], g[1],
                  g[0], g[5], g[4], g[7], g[6], g[8], g[9], g[10], g[11], g[12], g[13], g[14], g[15]);
    return s;
}

// A Decima String field is a pointer to its characters (or null).
std::string ReadString(const void* field) {
    const char* p = nullptr;
    char buf[96] = {};
    if (!Rd(field, &p, 8) || !p || !Rd(p, buf, sizeof(buf) - 1)) return {};
    buf[sizeof(buf) - 1] = 0;
    for (char* c = buf; *c; ++c)
        if (*c < 32 || *c > 126) *c = 0;
    return buf;
}

bool ReadList(void* player, std::vector<Raw>* out, void** current) {
    const char* pl = static_cast<const char*>(player);
    const char* res = nullptr;
    void* cur_ref = nullptr;
    std::int32_t count = 0;
    const char* data = nullptr;
    *current = nullptr;
    if (Rd(pl + 0x148, &cur_ref, 8) && cur_ref) Rd(cur_ref, current, 8);
    if (!Rd(pl + 0x30, &res, 8) || !res || !Rd(res + 0x20, &count, 4) || !Rd(res + 0x28, &data, 8) || !data) return false;
    if (count < 0 || count > kMax) return false;
    for (std::int32_t i = 0; i < count; ++i) {
        Raw r;
        const char* e = data + std::size_t(i) * 0x18;
        r.id = ReadString(e);
        void* ref = nullptr;
        if (Rd(e + 8, &ref, 8) && ref) Rd(ref, &r.object, 8);
        if (r.object && !Rd(static_cast<char*>(r.object) + 0x10, r.guid, 16)) r.object = nullptr;
        out->push_back(r);
    }
    return true;
}

bool CallSwitch(void* fn, void* player, const unsigned char* guid) {
    __try {
        reinterpret_cast<void(__fastcall*)(void*, const unsigned char*)>(fn)(player, guid);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}  // namespace

std::vector<Entry> List() {
    std::lock_guard<std::mutex> l(g_lock);
    return g_list;
}
void RequestSwitch(int index) {
    std::lock_guard<std::mutex> l(g_lock);
    g_request = index;
}
std::string LastNote() {
    std::lock_guard<std::mutex> l(g_lock);
    return g_note;
}

void Tick(void* local_entity) {
    static void* s_player = nullptr;
    static void* s_current = nullptr;
    static ULONGLONG s_read_ms = 0;
    void* player = local_entity ? game::LocalPlayer() : nullptr;
    const ULONGLONG now = GetTickCount64();
    int request;
    {
        std::lock_guard<std::mutex> l(g_lock);
        request = g_request, g_request = -1;
    }
    if (!player) {
        s_player = nullptr;
        return;
    }

    // Read the list when your player appears, after a switch, and every 2 s (a streamed character may load).
    if (player != s_player || request >= 0 || now - s_read_ms >= 2000) {
        s_read_ms = now;
        std::vector<Raw> raw;
        void* current = nullptr;
        const bool ok = ReadList(player, &raw, &current);
        std::vector<Entry> list;
        for (const Raw& r : raw)
            list.push_back({r.id, r.object ? std::string(game::ClassName(r.object)) + " " + GuidText(r.guid) : "not loaded",
                            r.object != nullptr, r.object && r.object == current});
        // A list entry can finish loading while the same Sam is still current.
        std::vector<nativecast::Key> ids;
        nativecast::Key selected{};
        bool complete = ok && !raw.empty();
        for (const Raw& r : raw) {
            nativecast::Key key{};
            std::memcpy(key.data(), r.guid, key.size());
            ids.push_back(key);
            if (key == nativecast::Key{}) complete = false;
            if (r.object && r.object == current) selected = key;
        }
        void *entity = nullptr, *owner = nullptr;
        const bool bound = Rd(static_cast<char*>(player) + 0x48, &entity, 8) && entity == local_entity &&
                           entity && Rd(static_cast<char*>(entity) + 0x338, &owner, 8) && owner == player;
        nativecast::Report(ids, complete, selected, bound);
        static std::vector<nativecast::Key> previous;
        static bool was_bound = false;
        const bool fresh = player != s_player || current != s_current || ids != previous || bound != was_bound;
        previous = std::move(ids);
        was_bound = bound;
        if (fresh) LOG("[native-cast] player list=%zu resolved=%d current=%s reciprocal=%d", raw.size(),
                       int(complete), nativecast::Hex(selected).c_str(), int(bound));
        if (fresh) {
            LOG("[chars] the game's playable characters: %d%s; now playing %s", int(raw.size()), ok ? "" : " (list not readable)",
                current ? game::ClassName(current) : "-");
            for (std::size_t i = 0; i < list.size(); ++i)
                LOG("[chars]   %d: \"%s\" %s%s", int(i), list[i].id.c_str(), list[i].what.c_str(), list[i].current ? " (now)" : "");
        }
        s_player = player, s_current = current;
        std::lock_guard<std::mutex> l(g_lock);
        g_list = std::move(list);
        g_raw = std::move(raw);
    }

    if (request >= 0) {
        Raw target;
        bool have = false;
        {
            std::lock_guard<std::mutex> l(g_lock);
            if (request < int(g_raw.size())) target = g_raw[request], have = true;
        }
        void* fn = game::Get().switch_character;
        char note[200];
        if (!have || !target.object)
            std::snprintf(note, sizeof(note), "Switch: that character is not loaded now.");
        else if (!fn)
            std::snprintf(note, sizeof(note), "Switch: the game's switch was not found in this version.");
        else
            std::snprintf(note, sizeof(note), "Switch to \"%s\": %s.", target.id.c_str(),
                          CallSwitch(fn, player, target.guid) ? "asked the game (it changes at its next step)" : "FAILED");
        LOG("[chars] %s", note);
        std::lock_guard<std::mutex> l(g_lock);
        g_note = note;
    }
}

}  // namespace ds2coop::characters
