#include "mod/facts.hpp"

#include <windows.h>
#include <intrin.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <map>
#include <mutex>

#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/session.hpp"
#include "mod/trace.hpp"

namespace ds2coop::facts {
namespace {

using Guid = std::array<std::uint8_t, 16>;
using Setter = std::uint64_t(__fastcall*)(std::uint64_t store, std::uint64_t context, std::uint64_t fact, std::uint64_t value,
                                          std::uint64_t e, std::uint64_t f);
enum Kind { kBool = 1, kInt = 2, kEnum = 3 };

// Every player's own copy has them (logs of three players, 2026-12-24): the global one, and two its natives and graphs
// share. Their place in this list goes over the link.
constexpr Guid kContexts[net::kSceneContexts] = {
    {0x62, 0xC1, 0x81, 0x14, 0xD2, 0xDD, 0x4C, 0x5F, 0xB3, 0x67, 0xC2, 0x0D, 0x1F, 0x63, 0xD2, 0x3F},
    {0x58, 0xD8, 0xF6, 0x0F, 0xAE, 0x77, 0x3A, 0x16, 0x88, 0x79, 0x2A, 0xD5, 0x09, 0xB4, 0xEB, 0x72},
    {0xC6, 0xC8, 0xBB, 0xFD, 0xD6, 0xE9, 0x46, 0x57, 0x83, 0xAA, 0xDA, 0x3B, 0xF5, 0x87, 0xE5, 0x84},
};

Setter g_original[4] = {};
std::atomic<std::uint64_t> g_store{0};      // the fact store, as the game passes it
std::atomic<std::uint64_t> g_vtable[4] = {};  // of a plain BooleanFact, IntegerFact, EnumFact
thread_local int t_unnoted = 0;

struct Noted {
    net::SceneFact fact;
    unsigned long long ms = 0, order = 0;
};
std::mutex g_lock;
std::map<std::pair<std::uint8_t, Guid>, Noted> g_noted, g_finish;  // by context and key; g_finish: while an order finished
unsigned long long g_order = 0;

// The graphs' code lies outside DS2.exe; an enum fact goes through one helper of the exe, for graphs only.
bool FromGraph(Kind kind, const void* caller) {
    static const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    static const auto size = reinterpret_cast<const IMAGE_NT_HEADERS*>(
        base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew)->OptionalHeader.SizeOfImage;
    return kind == kEnum || reinterpret_cast<std::uintptr_t>(caller) - base >= size;
}

// A fact resource: key +0x10, two flags +0x20 and +0x21, its initial value +0x28.
void Note(Kind kind, std::uint64_t store, const Guid* context, const char* fact, std::uint64_t value, const void* caller) {
    static const char* const kNames[] = {"", "BooleanFact", "IntegerFact", "EnumFact"};
    if (!g_vtable[kind] && game::IsClass(fact, kNames[kind])) g_vtable[kind] = *reinterpret_cast<const std::uint64_t*>(fact), g_store = store;
    if (!session::PartnerConnected() || !FromGraph(kind, caller)) return;
    const auto* c = std::find(std::begin(kContexts), std::end(kContexts), *context);
    if (c == std::end(kContexts)) return;
    net::SceneFact f;
    f.kind = static_cast<std::uint8_t>(kind), f.context = static_cast<std::uint8_t>(c - kContexts);
    f.flags = static_cast<std::uint8_t>((fact[0x20] ? 1 : 0) | (fact[0x21] ? 2 : 0));
    const std::size_t size = kind == kBool ? 1 : kind == kInt ? 4 : 16;
    Guid key;
    std::memcpy(key.data(), fact + 0x10, 16);
    std::memcpy(f.key, key.data(), 16);
    std::memcpy(f.value, kind == kEnum ? reinterpret_cast<const void*>(value) : &value, size);
    std::memcpy(f.initial, fact + 0x28, size);
    std::lock_guard<std::mutex> l(g_lock);
    if (t_unnoted) f.flags |= net::kFactOfFinish;
    (t_unnoted ? g_finish : g_noted)[{f.context, key}] = {f, GetTickCount64(), ++g_order};
}

template <Kind kKind>
std::uint64_t __fastcall Detour(std::uint64_t store, std::uint64_t context, std::uint64_t fact, std::uint64_t value,
                                std::uint64_t e, std::uint64_t f) {
    const void* caller = _ReturnAddress();
    trace::NoteFact(kKind, context, fact, value, caller);
    Note(kKind, store, reinterpret_cast<const Guid*>(context), reinterpret_cast<const char*>(fact), value, caller);
    return g_original[kKind](store, context, fact, value, e, f);
}

bool Call(Kind kind, const Guid& context, const char* fact, std::uint64_t value) {
    __try {
        g_original[kind](g_store, reinterpret_cast<std::uint64_t>(&context), reinterpret_cast<std::uint64_t>(fact), value, 0, 0);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}  // namespace

Unnoted::Unnoted() { ++t_unnoted; }
Unnoted::~Unnoted() { --t_unnoted; }

std::vector<net::SceneFact> Since(unsigned long long since_ms) {
    std::vector<Noted> found;
    {
        std::lock_guard<std::mutex> l(g_lock);
        for (const auto* list : {&g_finish, &g_noted})
            for (const auto& [key, n] : *list)
                if (n.ms >= since_ms) found.push_back(n);
    }
    std::sort(found.begin(), found.end(), [](const Noted& a, const Noted& b) {
        const bool fa = a.fact.flags & net::kFactOfFinish, fb = b.fact.flags & net::kFactOfFinish;
        return fa != fb ? fa : a.order < b.order;
    });
    std::vector<net::SceneFact> out;
    for (const Noted& n : found) out.push_back(n.fact);
    return out;
}

std::vector<net::SceneFact> NotSetHere(std::vector<net::SceneFact> list) {
    const unsigned long long now = GetTickCount64();
    std::lock_guard<std::mutex> l(g_lock);
    std::erase_if(list, [&](const net::SceneFact& f) {
        if (!(f.flags & net::kFactOfFinish)) return false;
        Guid key;
        std::memcpy(key.data(), f.key, 16);
        const auto it = g_finish.find({f.context, key});
        return it != g_finish.end() && now - it->second.ms < 60000;
    });
    return list;
}

// The setters and the message they send read only these fields of the fact, and its vtable (docs/re/party-vote.md).
int Write(const std::vector<net::SceneFact>& list) {
    int written = 0;
    for (const net::SceneFact& f : list) {
        const auto kind = static_cast<Kind>(f.kind);
        if (kind < kBool || kind > kEnum || f.context >= net::kSceneContexts || !g_original[kind] || !g_vtable[kind] || !g_store) continue;
        alignas(16) char fact[0x40] = {};
        alignas(16) std::uint8_t value[16];
        const std::uint64_t vtable = g_vtable[kind];
        std::memcpy(fact, &vtable, 8);
        std::memcpy(fact + 0x10, f.key, 16);
        fact[0x20] = f.flags & 1, fact[0x21] = f.flags >> 1 & 1;
        std::memcpy(fact + 0x28, f.initial, 16);
        std::memcpy(value, f.value, 16);
        std::uint64_t number = 0;
        std::memcpy(&number, value, kind == kBool ? 1 : 4);
        if (!Call(kind, kContexts[f.context], fact, kind == kEnum ? reinterpret_cast<std::uint64_t>(value) : number)) {
            LOG("[facts] a write failed in the game; no more of them");
            break;
        }
        ++written;
    }
    return written;
}

void Install() {
    const game::Addresses& a = game::Get();
    int n = 0;
    n += a.fact_bool_set && hooks::Create("fact_bool_set", reinterpret_cast<Setter>(a.fact_bool_set), &Detour<kBool>, &g_original[kBool]);
    n += a.fact_int_set && hooks::Create("fact_int_set", reinterpret_cast<Setter>(a.fact_int_set), &Detour<kInt>, &g_original[kInt]);
    n += a.fact_enum_set && hooks::Create("fact_enum_set", reinterpret_cast<Setter>(a.fact_enum_set), &Detour<kEnum>, &g_original[kEnum]);
    LOG("[facts] %d of 3 setters watched", n);
}

}  // namespace ds2coop::facts
