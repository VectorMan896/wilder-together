#include "mod/voice.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "mod/bodies_logic.hpp"
#include "mod/castload.hpp"
#include "mod/edition.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/selfcheck.hpp"
#include "mod/session.hpp"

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

// The harmonica's tunes are lines of the player's too (EDSPlayerMusicKind 2). The player's voice helper (+0x5730) keeps at +0x1DD whether
// the line now playing is one, set as the line is asked for, before its sound starts. Same places in both game versions.
void* Helper() { return Rd<void*>(g_me.load(std::memory_order_relaxed), 0x5730); }
bool Harmonica() { return Rd<std::uint8_t>(Helper(), 0x1DD) != 0; }

// What Sam plays: the helper's lines are at +0x48, 0x50 each, the one playing is +0x60 (-1: none); a line's +0 is its situation, its
// +0x30 the game's notes on that: +0x30 which music the BB likes (-1: none), +0x31 the music (1 whistled, 2 the harmonica).
struct Music {
    int kind = 0, like = -1;
    std::uint32_t situation = 0;
    bool operator==(const Music&) const = default;
};
Music Playing() {
    void* const helper = Helper();
    const int at = Rd<int>(helper, 0x60);
    char* const lines = Rd<char*>(helper, 0x48);
    if (!lines || at < 0 || at >= Rd<int>(helper, 0x40)) return {};
    const char* const line = lines + std::size_t(at) * 0x50;
    void* const notes = Rd<void*>(line, 0x30);
    const int kind = Rd<std::uint8_t>(notes, 0x31);
    return kind ? Music{kind, Rd<std::int8_t>(notes, 0x30), Rd<std::uint32_t>(line, 0)} : Music{};
}
const char* MusicName(int kind) { return kind == 1 ? "whistles" : kind == 2 ? "plays the harmonica" : kind ? "plays something else" : "plays nothing"; }

// Log only, each change: how Sam does with and without a harmonica (the owner, 2026-12-30).
void WatchMusic(void* me, bool wearing) {
    struct Seen {
        void* harmonica = nullptr;
        int held = -1;  // DSPlayerHarmonicaComponent +0x50: 0 at rest, 1 and 2 turned in the hand
        Music music;
        bool wearing = false;
        bool operator==(const Seen&) const = default;
    };
    static Seen s_seen;
    static void* s_me = nullptr;
    static void* s_part = nullptr;
    Seen now{me ? game::EquipmentEntity(me, 16) : nullptr, -1, me ? Playing() : Music{}, wearing};
    if (now.harmonica != s_seen.harmonica) s_part = game::FindComponent(now.harmonica, "DSPlayerHarmonicaComponent");
    if (now.harmonica && s_part) now.held = Rd<int>(s_part, 0x50);
    if (me == s_me && now == s_seen) return;
    s_me = me;
    s_seen = now;
    if (me)
        LOG("[harmonica] %s, %s: Sam %s (situation %08X, the BB's music %d), the harmonica's own state %d",
            now.harmonica ? "one on you" : "none on you", wearing ? "wearing a character" : "as Sam", MusicName(now.music.kind),
            now.music.situation, now.music.like, now.held);
}

// ---- Your lines, for the others (docs/re/partner-sounds.md) ----
// A partner's body has no voice of its own: its helper runs only for the local player. So each line that starts is told by its GUID, and the
// others play its sound on the body as the sound of an animation, which their game does all the time. Dev edition until heard in the game.
using Sentence = std::array<std::uint8_t, 16>;
std::atomic<bool> g_share{false};
std::mutex g_said_lock;
std::vector<Sentence> g_said;  // started since the last frame

void Said(void* job) {
    Sentence s{};
    void* const sentence = Rd<void*>(Rd<void*>(job, 0xC8), 0);
    if (!sentence || !game::ReadMemory(static_cast<const char*>(sentence) + 0x10, s.data(), s.size())) return;
    std::lock_guard<std::mutex> l(g_said_lock);
    if (g_said.size() < 4) g_said.push_back(s);
}

// The sound of one of the player's lines (LocalizedSimpleSoundResource), from your own helper's table: +0x30 its situations, each with its
// lines (arrays: +0x20 how many, +0x28 where), a line's +0x20 the sentence, its +0x38 the sound. What else you say (talks) is not in it.
void* SoundOf(const Sentence& guid) {
    void* const group = Rd<void*>(Helper(), 0x30);
    if (!group || !game::IsKindOf(group, ".?AVDSSituationSentenceGroupResource@@")) return nullptr;
    const auto each = [](void* list, auto&& f) -> void* {
        const int n = std::min(Rd<int>(list, 0x20), 4096);
        char* const at = Rd<char*>(list, 0x28);
        for (int i = 0; at && i < n; ++i)
            if (void* const found = f(Rd<void*>(at, std::size_t(i) * 8))) return found;
        return nullptr;
    };
    void* const sound = each(group, [&](void* situation) {
        return each(situation, [&](void* line) -> void* {
            void* const sentence = Rd<void*>(line, 0x20);
            return sentence && Rd<Sentence>(sentence, 0x10) == guid ? Rd<void*>(sentence, 0x38) : nullptr;
        });
    });
    return sound && game::IsKindOf(sound, ".?AVLocalizedSimpleSoundResource@@") ? sound : nullptr;
}

bool SendSound(void* body, void* sound) {
    alignas(32) char m[0x80] = {};  // MsgAnimationSoundEvent
    const int no_event = 0x7FFFFFFF;  // of no animation: the sound component looks it up in its lists
    const float unturned[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    std::memcpy(m, &game::Get().sound_msg_vtable, 8);
    std::memcpy(m + 0x10, &no_event, 4), std::memcpy(m + 0x18, &sound, 8), std::memcpy(m + 0x30, unturned, sizeof(unturned));
    __try {
        reinterpret_cast<void(__fastcall*)(void*, void*, int)>(game::Get().entity_send_msg)(body, m, 0);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Whether the body's sound component has that sound in its list of what plays now: 0x18 bytes each, +0x10 set when used; its +8 the sound
// instance, which names what it was made from at +0x178.
bool Plays(void* body, void* sound) {
    void* const rep = Rd<void*>(game::FindComponent(body, "DSCustomSoundComponent"), 0x40);
    const char* const list = Rd<const char*>(rep, 0x38);
    for (int i = 0, n = std::min(Rd<int>(rep, 0x44), 1024); list && i < n; ++i) {
        if (!Rd<std::uint32_t>(list, i * 0x18 + 0x10)) continue;
        void* const instance = Rd<void*>(Rd<void*>(list, i * 0x18), 8);
        if (Rd<void*>(Rd<void*>(Rd<void*>(instance, 0x178), 0), 0x20) == sound) return true;
    }
    return false;
}

struct OnBody {
    int slot = 0;
    void *body = nullptr, *sound = nullptr;
    std::string who;
    unsigned long long since = 0;
};
bool g_lines_off = false;

void ShareLines(void* local_entity) {
    static std::vector<OnBody> s_playing;
    static int s_logged = 0;
    const unsigned long long now = GetTickCount64();
    const auto play = [&](const Sentence& line, const char* who, int slot) {
        void* const body = game::BodyInSlot(slot);
        game::WorldTransform at{}, you{};
        const game::GameState state = game::ReadGameState();
        if (g_lines_off || state.loading || state.cutscene || !body || !local_entity || !game::GetWorldTransform(body, &at) || !game::GetWorldTransform(local_entity, &you) ||
            std::hypot(at.pos[0] - you.pos[0], at.pos[1] - you.pos[1], at.pos[2] - you.pos[2]) > 40)  // the copies' sounds end there (mute.cpp)
            return;
        void* const sound = SoundOf(line);
        if (sound && !SendSound(body, sound)) {
            g_lines_off = true;
            LOG("[voice] FAULT playing a partner's line: off for this game run");
        }
        if (s_logged++ < 300)
            LOG("[voice] %s says %02X%02X%02X%02X: %s", who, line[0], line[1], line[2], line[3], !sound ? "not a line of this game" : g_lines_off ? "a fault" : "given to their body");
        if (!sound || g_lines_off) selfcheck::Auto("partner-grunts", false, "a line of %s: %s", who, sound ? "a fault" : "not in this game's table");
        else s_playing.push_back({slot, body, sound, who, now});
    };

    const bool alone = !session::PartnerConnected();
    std::vector<Sentence> said;
    {
        std::lock_guard<std::mutex> l(g_said_lock);
        said.swap(g_said);
    }
    for (const Sentence& s : said) {
        if (!SoundOf(s)) continue;  // a talk, no line of the table
        if (alone) play(s, "you", 1);
        else session::QueueLine({0, s});
    }
    std::vector<session::PartnerLine> in;
    session::TakePartnerLines(&in);
    const int me = session::MyPlayer();
    for (const session::PartnerLine& p : in) {
        const int slot = me >= 0 ? bodies::SlotOfPlayer(p.player + 1, me + 1) : 0;
        if (slot > 0) play(p.line.sentence, session::DisplayName(p.player).c_str(), slot);
    }
    std::erase_if(s_playing, [&](const OnBody& p) {
        if (p.body != game::BodyInSlot(p.slot)) return true;  // gone
        const bool plays = Plays(p.body, p.sound);
        if (!plays && now < p.since + 1500) return false;
        selfcheck::Auto("partner-grunts", plays, plays ? "the body of %s plays the line" : "the body of %s did not play the line in 1.5 s", p.who.c_str());
        if (plays) selfcheck::Ask("partner-grunts", alone ? "You made a sound: did you hear it from the F8 body too?" : "%s just made a sound: did you hear their voice, from where they stand?", p.who.c_str());
        return true;
    });
}

using VoiceStartFn = void*(__fastcall*)(void* job, void* out);
VoiceStartFn g_voice_start = nullptr;
void* __fastcall VoiceStartDetour(void* job, void* out) {
    void* const r = g_voice_start(job, out);
    if (!(Rd<std::uint32_t>(job, 0x6C) & 8)) return r;
    const char* outcome = "";
    const bool wearing = g_wearing.load(std::memory_order_relaxed);
    if (Harmonica()) {
        outcome = ": the harmonica, not muted";
        const float gain = Rd<float>(InstanceOf(job), 0x124);
        LOG("[harmonica] its sound starts, %s: gain %.2f", wearing ? "wearing a character" : "as Sam", gain);
        if (wearing) {
            selfcheck::Auto("harmonica-heard", gain > 0, "the tune's gain is %.2f while you wear a character", gain);
            selfcheck::Ask("harmonica-heard", "You play the harmonica as another character. Do you hear it?");
        }
    } else if (g_mute.load(std::memory_order_relaxed)) {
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
    Note("line", Rd<void*>(Rd<void*>(job, 0xC8), 0), wearing, outcome);
    if (kDevTools && g_share.load(std::memory_order_relaxed) && *static_cast<const char*>(out) && !Harmonica()) Said(job);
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
    WatchMusic(local_entity, wearing);
    if constexpr (kDevTools) {
        g_share.store(local_entity && !wearing && !s.cutscene && !s.loading && !game::PrivateRoom(s) && game::Get().sound_msg_vtable && game::Get().entity_send_msg);
        ShareLines(local_entity);
    }
}

}  // namespace ds2coop::voice
