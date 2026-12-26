#include "mod/nativecast.hpp"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <utility>

#include "mod/game.hpp"
#include "mod/log.hpp"

namespace ds2coop::nativecast {
namespace {
using Address = std::uintptr_t;
template<class T>
bool Read(Address at, T& value) {
    return at && at <= UINTPTR_MAX - sizeof(T) &&
           game::ReadMemory(reinterpret_cast<const void*>(at), &value, sizeof(value));
}

struct Capture {
    Key setup{}, body{};
    std::string name;
    std::vector<std::string> fields;
    bool readable = true;
    bool reported = false;
    Control last = Control::unknown;
};
std::mutex mutex;
std::vector<Capture> captures;
constexpr std::size_t kLimit = 64;
std::atomic<unsigned> observed{}, identified{};

bool Describe(Capture& c, Address field, std::string_view name) {
    Address object{};
    if (!Read(field, object)) return false;
    if (!object) {
        c.fields.emplace_back(std::string(name) + " none");
        return true;
    }
    Key id{};
    if (object > UINTPTR_MAX - 32 || !Read(object + 0x10, id)) return false;
    c.fields.emplace_back(std::string(name) + " " + game::ClassName(reinterpret_cast<void*>(object)) +
                          " " + Hex(id));
    return true;
}

void References(Capture& c, Address header, std::string_view name, bool keys = false) {
    const auto first = c.fields.size();
    const bool ok = Array(header, keys ? sizeof(Key) : sizeof(Address),
        [](Address a, auto& value) { return Read(a, value); },
        [&](Address at) {
            if (!keys) return Describe(c, at, name);
            Key id{};
            if (!Read(at, id)) return false;
            c.fields.emplace_back(std::string(name) + " " + Hex(id));
            return true;
        });
    c.readable &= ok;
    c.fields.emplace_back(std::string(name) + " count=" + std::to_string(c.fields.size() - first) +
                          (ok ? "" : " incomplete"));
}

bool Known(const Capture& c, const Key& setup, const Key& body) {
    return c.setup == setup && c.body == body;
}
}  // namespace

// Called synchronously on stream completion. Offsets are from the game's type
// descriptions, documented in docs/re/native-cast.md. No binding or spawning.
void Observe(const void* object, const unsigned char* stream_key) {
    if (!object || !stream_key) return;
    const std::string_view type = game::ClassName(object);
    const bool concrete = type == ".?AVSpawnSetup@@";
    if (!concrete && type != ".?AVSpawnSetupConcrete@@") return;
    observed.fetch_add(1, std::memory_order_relaxed);
    const auto base = reinterpret_cast<Address>(object);
    Address body{};
    Capture c;
    if (base > UINTPTR_MAX - 0x108 || !Read(base + 0x10, c.setup) || c.setup == Key{} ||
        !std::equal(c.setup.begin(), c.setup.end(), stream_key) || !Read(base + 0x28, body) ||
        !body || body > UINTPTR_MAX - 0xB8 || !Read(body + 0x10, c.body)) return;
    identified.fetch_add(1, std::memory_order_relaxed);
    c.name = Subject(Hex(c.body));
    if (c.name.empty() || !game::IsKindOf(reinterpret_cast<void*>(body), ".?AVEntityResource@@")) return;
    auto match = [&](const Capture& old) { return Known(old, c.setup, c.body); };
    {
        std::lock_guard lock(mutex);
        const auto it = std::find_if(captures.begin(), captures.end(), match);
        if (it != captures.end() && it->readable) return;
    }
    // SpawnSetupData is a secondary base at +0x20, distinct from the
    // EntityResource's own list. Keep the two lists separate and in order.
    c.fields.emplace_back(concrete ? "class SpawnSetup" : "class SpawnSetupConcrete");
    c.readable &= Describe(c, base + 0x30, "impostor");
    c.readable &= Describe(c, base + 0x38, "graph");
    c.readable &= Describe(c, base + 0x40, "faction");
    c.readable &= Describe(c, base + 0x60, "destructibility");
    if (concrete) {
        c.readable &= Describe(c, base + 0xE8, "loadout");
        c.readable &= Describe(c, base + 0xF0, "variant");
        c.readable &= Describe(c, base + 0xF8, "ai-properties");
        c.readable &= Describe(c, base + 0x100, "hit-reactions");
    }
    std::uint8_t invulnerable{}, mortal{};
    float health{};
    if (Read(base + 0x58, invulnerable) && Read(base + 0x59, mortal) && Read(base + 0x5C, health)) {
        c.fields.emplace_back("invulnerable=" + std::to_string(invulnerable) + " die-at-zero=" +
                              std::to_string(mortal) + " max-health=" + std::to_string(health));
    } else c.readable = false;
    References(c, base + 0x48, "fact");
    References(c, base + 0x68, "setup-component");
    References(c, base + 0x78, "ancestor", true);
    References(c, body + 0x48, "body-component");
    Key check{};
    Address still{};
    if (!Read(base + 0x10, check) || check != c.setup || !Read(base + 0x28, still) || still != body ||
        !Read(body + 0x10, check) || check != c.body) return;
    std::lock_guard lock(mutex);
    auto it = std::find_if(captures.begin(), captures.end(), match);
    if (it == captures.end()) {
        if (captures.size() < kLimit) captures.push_back(std::move(c));
    } else if (!it->readable && c.readable) {
        *it = std::move(c);
    }
}

void Report(const std::vector<Key>& list, bool complete, const Key& current, bool attached) {
    static unsigned last_count = 0;
    const auto count = observed.load(std::memory_order_relaxed);
    if (count && (!last_count || count - last_count >= 100)) {
        LOG("[native-cast] setup observations=%u with body key=%u", count, identified.load(std::memory_order_relaxed));
        last_count = count;
    }
    std::vector<Capture> pending;
    {
        std::lock_guard lock(mutex);
        for (auto& c : captures) {
            const auto state = Compare(c.setup, list, complete, current, attached);
            if (c.reported && state == c.last) continue;
            c.last = state;
            pending.push_back(c);
            c.reported = true;
            c.fields.clear();
        }
    }
    constexpr const char* states[] = {"unknown", "absent", "listed", "current", "current+bound"};
    for (const auto& c : pending) {
        const auto id = Hex(c.setup);
        LOG("[native-cast] %s setup=%s body=%s fields=%s player=%s", c.name.c_str(), id.c_str(),
            Hex(c.body).c_str(), c.readable ? "read" : "partial", states[static_cast<int>(c.last)]);
        for (const auto& field : c.fields) LOG("[native-cast] %s %s", id.c_str(), field.c_str());
    }
}

}  // namespace ds2coop::nativecast
