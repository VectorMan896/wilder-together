#include "mod/voice.hpp"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <map>
#include <mutex>
#include <string>

#include "mod/castload.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"

namespace ds2coop::voice {
namespace {

std::atomic<void*> g_me{nullptr};
std::atomic<bool> g_wearing{false}, g_mute{false};

template <class T>
T Rd(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}

std::string Guid(const void* resource) {
    std::uint8_t g[16] = {};
    if (resource) game::ReadMemory(static_cast<const char*>(resource) + 0x10, g, 16);
    char b[33];
    for (int i = 0; i < 16; ++i) std::snprintf(b + 2 * i, 3, "%02X", g[i]);
    return b;
}

// Logged the first time for each sound, apart for worn or not. Any thread.
void Note(const char* what, const void* resource, bool wearing, const char* outcome) {
    static std::mutex s_lock;
    static std::map<std::string, bool> s_seen;
    const std::string id = Guid(resource);
    {
        std::lock_guard<std::mutex> l(s_lock);
        if (s_seen.size() >= 400 || !s_seen.emplace(std::string(what) + (wearing ? "+" : "-") + id + outcome, true).second) return;
    }
    LOG("[voice] %s %s (%s), %s%s", what, id.c_str(), resource ? game::ClassName(resource) : "none",
        wearing ? "wearing a character" : "as Sam", outcome);
}

// The voice job (0x388420 fills it): +0x6C owner flags (8: the local player's), +0xC8 -> its current sentence, +0xD8 a
// holder whose second function gives the sound instance. The instance's gain is +0x124, copied to +0x278 as it starts;
// the audio update multiplies by +0x278 when +0x276 is set (0x26AFEE3).
void* InstanceOf(void* job) {
    void* holder = Rd<void*>(job, 0xD8);
    if (!holder) return nullptr;
    __try {
        return (*reinterpret_cast<void*(__fastcall***)(void*)>(holder))[1](holder);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

using VoiceStartFn = void*(__fastcall*)(void* job, void* out);
VoiceStartFn g_voice_start = nullptr;
void* __fastcall VoiceStartDetour(void* job, void* out) {
    void* const r = g_voice_start(job, out);
    if (!(Rd<std::uint32_t>(job, 0x6C) & 8)) return r;
    const char* outcome = "";
    if (g_mute.load(std::memory_order_relaxed)) {
        outcome = ": NOT muted, no sound to turn down";
        void* sound = InstanceOf(job);
        if (sound && game::IsKindOf(sound, ".?AVSoundInstance@@")) {
            const float zero = 0;
            const std::uint8_t changed = 1;
            char* s = static_cast<char*>(sound);
            if (game::WriteMemory(s + 0x124, &zero, 4) && game::WriteMemory(s + 0x278, &zero, 4) &&
                game::WriteMemory(s + 0x276, &changed, 1))
                outcome = ": muted";
        }
    }
    Note("line", Rd<void*>(Rd<void*>(job, 0xC8), 0), g_wearing.load(std::memory_order_relaxed), outcome);
    return r;
}

// Log only: SoundComponent (+0x48 its entity), the message's sound resource at +0x18.
using AnimationSoundFn = void(__fastcall*)(void* component, void* msg);
AnimationSoundFn g_animation_sound = nullptr;
void __fastcall AnimationSoundDetour(void* component, void* msg) {
    void* const me = g_me.load(std::memory_order_relaxed);
    if (me && Rd<void*>(component, 0x48) == me)
        Note("animation sound", Rd<void*>(msg, 0x18), g_wearing.load(std::memory_order_relaxed), "");
    g_animation_sound(component, msg);
}

}  // namespace

void Install() {
    const game::Addresses& a = game::Get();
    const bool lines = a.voice_start && hooks::Create("voice_start", a.voice_start, &VoiceStartDetour, &g_voice_start);
    const bool sounds = a.animation_sound &&
                        hooks::Create("animation_sound", a.animation_sound, &AnimationSoundDetour, &g_animation_sound);
    LOG("[voice] Sam's lines while you wear a character: %s; his animations' sounds: %s", lines ? "muted" : "NOT muted, address missing",
        sounds ? "logged" : "not logged, address missing");
}

void Tick(void* local_entity) {
    const game::GameState s = game::ReadGameState();
    const bool wearing = local_entity && castload::WornEntity() && !game::PrivateRoom(s);
    g_me.store(local_entity);
    g_wearing.store(wearing);
    g_mute.store(wearing && !s.cutscene && !s.loading);
}

}  // namespace ds2coop::voice
