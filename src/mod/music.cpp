#include "mod/music.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>

#include "mod/feed.hpp"
#include "mod/game.hpp"
#include "mod/log.hpp"
#include "mod/mute.hpp"
#include "mod/selfcheck.hpp"
#include "mod/session.hpp"
#include "net/music.hpp"

namespace ds2coop::music {
namespace {

// The manager's fields (docs/re/music-player.md).
constexpr std::size_t kState = 0x1910, kBanned = 0x1912, kPlayingId = 0x1920, kNumber = 0x1924, kCount = 0x1938, kList = 0x1940;
constexpr std::size_t kEntry = 0x38;
constexpr int kMaxSongs = 100;  // the game's own table has this many places

std::mutex g_lock;
Now g_now;
std::vector<Song> g_songs;
std::string g_note;
Ask g_ask = Ask::none;
int g_value = 0;

template <class T>
T Read(const void* base, std::size_t at) {
    T v{};
    if (base) game::ReadMemory(static_cast<const char*>(base) + at, &v, sizeof(v));
    return v;
}
std::string Text(const void* string) {
    char text[96]{};
    if (!string || !game::ReadMemory(string, text, sizeof(text) - 1)) return "";
    return text;
}
template <class R, class... A>
R Call(void* fn, A... a) {
    return reinterpret_cast<R(__fastcall*)(A...)>(fn)(a...);
}

struct Found {
    Song song;
    void* entry = nullptr;
};
std::vector<Found> List(void* player) {
    std::vector<Found> out;
    auto* const list = Read<char*>(player, kList);
    const int count = Read<int>(player, kCount);
    if (!list || count <= 0 || count > kMaxSongs) return out;
    for (int i = 0; i < count; ++i) {
        char* const entry = list + i * kEntry;
        void* const track = Read<void*>(entry, 0x10);
        if (!track || Read<std::uint8_t>(entry, 0x35)) continue;  // the game refuses to play it
        out.push_back({{Read<int>(track, 0x20), Read<std::uint16_t>(track, 0x24), Text(Read<void*>(entry, 0)), Text(Read<void*>(entry, 8))}, entry});
    }
    return out;
}

void Say(std::string text) {
    LOG("[music] %s", text.c_str());
    std::lock_guard<std::mutex> l(g_lock);
    g_note = std::move(text);
}

// The song's sound in the sound engine: what it needs to start partway.
struct Sound {
    unsigned playing = 0, event = 0;
    std::uint64_t object = 0;
} g_sound;

// What was asked, until the game shows its result.
struct Check {
    ULONGLONG at = 0;
    Ask what = Ask::none;
    int value = 0;
} g_check;
int g_seek_way = 0;  // which of the sound engine's calls is tried: 0 did nothing in the game (2026-12-26), the next follow by themselves
constexpr int kSeekWays = 4;

void Do(void* player, Ask what, int value) {
    const auto& a = game::Get();
    if (what == Ask::play) {
        if (const int why = Read<std::uint16_t>(player, kBanned)) {  // the menu refuses too
            char text[96];
            std::snprintf(text, sizeof(text), "the game does not allow music here (reason %X)", why);
            return Say(text);
        }
        const auto list = List(player);
        const auto it = std::find_if(list.begin(), list.end(), [&](const Found& f) { return f.song.number == value; });
        if (it == list.end()) return Say("you do not have song " + std::to_string(value));
        Call<void>(a.music_play, player, it->entry);
    } else if (what == Ask::pause) {
        Call<void>(a.music_pause, player);
    } else if (what == Ask::resume) {
        Call<void>(a.music_resume, player);
    } else if (what == Ask::stop) {
        Call<void>(a.music_stop, player, -1);
    } else if (what == Ask::seek) {
        using SeekFn = int(__cdecl*)(unsigned event, std::uint64_t object, int ms, bool to_marker, unsigned playing);
        using SeekPartFn = int(__cdecl*)(unsigned event, std::uint64_t object, float part, bool to_marker, unsigned playing);
        static const auto seek = reinterpret_cast<SeekFn>(
            GetProcAddress(GetModuleHandleW(nullptr), "?SeekOnEvent@SoundEngine@AK@@YA?AW4AKRESULT@@I_KH_NI@Z"));
        static const auto seek_part = reinterpret_cast<SeekPartFn>(
            GetProcAddress(GetModuleHandleW(nullptr), "?SeekOnEvent@SoundEngine@AK@@YA?AW4AKRESULT@@I_KM_NI@Z"));
        if (!seek || !seek_part || !g_sound.event) return Say(seek ? "cannot go to a place in the song: its sound is not known" : "cannot go to a place in the song: no call for it");
        int length = 0;
        const int number = Read<int>(player, kNumber);
        for (const Found& f : List(player))
            if (f.song.number == number) length = f.song.seconds;
        if (length <= 0) return Say("cannot go to a place in the song: its length is not known");
        const bool part = g_seek_way & 1;                                  // by share of its length, not by time
        const unsigned playing = g_seek_way & 2 ? 0 : g_sound.playing;     // whatever that event plays on that object
        const int result = part ? seek_part(g_sound.event, g_sound.object, float(value) / length, false, playing)
                                : seek(g_sound.event, g_sound.object, value * 1000, false, playing);
        LOG("[music] seek way %d (%s, %s): event %08X object %llX playing %u to %d of %d s: result %d", g_seek_way, part ? "share" : "time",
            playing ? "this sound" : "any sound", g_sound.event, static_cast<unsigned long long>(g_sound.object), playing, value, length, result);
    }
    g_check = {GetTickCount64() + (what == Ask::play ? 4000 : 1500), what, value};
}

std::atomic<bool> g_together{false};
net::ListenTogether g_listen;

// The others' songs here, and yours to them. `length` and `title`: of the song playing now.
void Together(void* player, const Now& now, const Song& song, ULONGLONG t) {
    const int me = session::MyPlayer();
    if (!session::Active() || me < 0) return g_listen = {}, void();
    if (!g_together) {
        g_listen.Off();
        return session::PublishMusic({});
    }
    net::Music theirs[net::ListenTogether::kPlayers];
    std::array<const net::Music*, net::ListenTogether::kPlayers> others{};
    for (int p = 0; p < net::ListenTogether::kPlayers; ++p)
        if (p != me && session::PlayerConnected(p) && session::ReadMusic(p, &theirs[p])) others[p] = &theirs[p];
    const net::ListenTogether::Mine mine{static_cast<net::MusicState>(now.state), now.number, now.seconds, song.seconds,
                                         !Read<std::uint16_t>(player, kBanned), g_sound.playing};
    const auto step = g_listen.Tick(t, me, mine, others, [&](int number) {
        const auto list = List(player);
        return std::any_of(list.begin(), list.end(), [&](const Found& f) { return f.song.number == number; });
    });
    static net::Music s_sent;
    net::Music out = g_listen.Out(mine);
    if (out.number == song.number) out.title = song.title;
    if (!out.SameAs(s_sent))
        LOG("[listen] yours to the others: state %d, song %d \"%s\", start %u, turn %u%s", static_cast<int>(out.state), out.number, out.title.c_str(),
            out.start, out.turn, step.leader < 0 && out.turn ? ": you lead" : "");
    session::PublishMusic(s_sent = out);
    // Your song: who does not hear it, and why, once per start.
    static std::uint32_t s_start = 0;
    static ULONGLONG s_since = 0;
    static bool s_told[net::ListenTogether::kPlayers]{};
    if (out.start != s_start) s_start = out.start, s_since = t, std::fill(std::begin(s_told), std::end(s_told), false);
    if (step.leader < 0 && out.turn && out.state == net::MusicState::playing && t - s_since > 5000)
        for (int p = 0; p < net::ListenTogether::kPlayers; ++p) {
            if (!others[p] || s_told[p] || others[p]->state != net::MusicState::none) continue;
            s_told[p] = true;
            const int why = others[p]->seconds;
            LOG("[listen] player %d does not play your song: %s", p + 1,
                why == net::kHearsNotNow ? "the game allows no music there now" : why == net::kHearsOn ? "on, but no song" : "off there, or an older build");
            if (why == net::kHearsNotNow) feed::Post("%s can't hear your song yet: the game allows no music there now", session::DisplayName(p).c_str());
            if (why == net::kHearsOff) feed::Post("%s doesn't hear your song: Listen together is off there", session::DisplayName(p).c_str());
        }
    if (step.tell >= 0) {
        const net::Music& l = theirs[step.tell];
        feed::Post(step.locked ? "%s plays %s (you do not have this song)" : "%s plays %s", session::DisplayName(step.tell).c_str(),
                   l.title.empty() ? "a song" : l.title.c_str());
        LOG("[listen] player %d plays song %d \"%s\": %s", step.tell + 1, l.number, l.title.c_str(), step.locked ? "NOT in this game's list" : "yours too");
    }
    // Following somebody: the same song here within 8 s.
    static ULONGLONG s_judged = 0;
    static int s_song = 0, s_same = -1;
    if (step.leader >= 0 && step.leader != me && theirs[step.leader].state == net::MusicState::playing && mine.allowed && now.state != State::paused &&
        std::any_of(g_songs.begin(), g_songs.end(), [&](const Song& x) { return x.number == theirs[step.leader].number; })) {
        const net::Music& l = theirs[step.leader];
        const int same = now.state == State::playing && now.number == l.number;
        if (s_song != l.number || s_same != same) s_song = l.number, s_same = same, s_judged = t + 8000;
        if (s_judged && t >= s_judged) {
            s_judged = 0;
            selfcheck::Auto("jukebox-same", same, "%s plays song %d at %d s, you song %d at %d s", session::DisplayName(step.leader).c_str(), l.number, l.seconds, now.number, now.seconds);
            if (same) selfcheck::Ask("jukebox-same", "Do you hear the same song as %s, at about the same place?", session::DisplayName(step.leader).c_str());
        }
    } else {
        s_song = 0, s_same = -1, s_judged = 0;
    }
    using Act = net::ListenTogether::Do;
    static constexpr Ask kAsk[] = {Ask::none, Ask::play, Ask::pause, Ask::resume, Ask::stop};
    if (step.act == Act::nothing) return;
    LOG("[listen] following player %d: %s %d (theirs at %d s)", step.leader + 1,
        step.act == Act::play ? "play song" : step.act == Act::pause ? "pause song" : step.act == Act::resume ? "resume song" : "stop song",
        step.act == Act::play ? step.number : now.number, theirs[step.leader].seconds);
    Do(player, kAsk[static_cast<int>(step.act)], step.number);
}

}  // namespace

void SetTogether(bool on) { g_together = on; }
void Loading() { g_listen.Loaded(); }

void Tick() {
    const auto& a = game::Get();
    if (!a.music_current || !a.music_play || !a.music_pause || !a.music_resume || !a.music_stop || !a.music_seconds || !a.music_global) return;
    void* const player = Read<void*>(a.music_global, 0);
    if (!player) return;

    Now now;
    const int state = Read<std::uint8_t>(player, kState);
    now.number = Read<int>(player, kNumber);
    now.state = !now.number ? State::none : state == 1 || state == 5 ? State::playing : state == 3 || state == 4 || state == 6 ? State::silenced : State::paused;
    if (now.number) now.seconds = Call<int>(a.music_seconds, player);

    if (const unsigned playing = Read<unsigned>(player, kPlayingId); playing != g_sound.playing) {
        g_sound = {playing};
        if (playing) {
            const bool known = game::PostedAs(playing, &g_sound.event, &g_sound.object);
            LOG("[music] the song's sound: playing %u, %s event %08X on %llX", playing, known ? "from" : "NOT seen, no",
                g_sound.event, static_cast<unsigned long long>(g_sound.object));
        }
    }

    Ask what;
    int value;
    std::vector<Found> list;
    static ULONGLONG s_list_at = 0;
    const ULONGLONG t = GetTickCount64();
    const bool reread = t >= s_list_at;
    if (reread) s_list_at = t + 5000, list = List(player);
    static Now s_logged;
    static std::size_t s_songs = 0;
    Song song;
    {
        std::lock_guard<std::mutex> l(g_lock);
        g_now = now;
        if (reread) {
            g_songs.clear();
            for (const auto& f : list) g_songs.push_back(f.song);
        }
        for (const auto& s : g_songs)
            if (s.number == now.number) song = s;
        what = g_ask, value = g_value;
        g_ask = Ask::none;
    }
    if (reread && list.size() != s_songs) LOG("[music] you have %zu songs", s_songs = list.size());
    if (now.state != s_logged.state || now.number != s_logged.number) {
        static const char* const kStates[] = {"none", "playing", "paused", "silenced by the game"};
        LOG("[music] %s: song %d \"%s\" by \"%s\", at %d of %d s (state %d, banned %X)", kStates[static_cast<int>(now.state)], now.number,
            song.title.c_str(), song.artist.c_str(), now.seconds, song.seconds, state, Read<std::uint16_t>(player, kBanned));
        s_logged = now;
    }

    if (what != Ask::none) Do(player, what, value);
    Together(player, now, song, t);
    if (g_check.at && t >= g_check.at) {
        const Check c = g_check;
        g_check = {};
        bool ok = false;
        std::string text;
        if (c.what == Ask::play) ok = now.number == c.value && now.state == State::playing && now.seconds > 0, text = "started from the mod";
        if (c.what == Ask::pause) ok = now.state == State::paused, text = "paused from the mod";
        if (c.what == Ask::resume) ok = now.state == State::playing, text = "resumed from the mod";
        if (c.what == Ask::stop) ok = now.state == State::none, text = "stopped from the mod";
        if (c.what == Ask::seek) ok = std::abs(now.seconds - c.value) <= 4, text = "moved to " + std::to_string(c.value) + " s";
        if (c.what == Ask::seek && !ok && now.state == State::playing && g_seek_way + 1 < kSeekWays) {
            LOG("[music] seek way %d did not move the song (at %d s): the next one", g_seek_way++, now.seconds);
            return Do(player, Ask::seek, c.value);
        }
        if (c.what == Ask::seek) text += " (way " + std::to_string(g_seek_way) + ")";
        Say((ok ? "OK, " : "FAILED, not ") + text + ": song " + std::to_string(now.number) + " at " + std::to_string(now.seconds) + " s");
        if (c.what == Ask::seek && !ok) g_seek_way = 0;
    }
}

Now Playing() {
    std::lock_guard<std::mutex> l(g_lock);
    return g_now;
}
std::vector<Song> Songs() {
    std::lock_guard<std::mutex> l(g_lock);
    return g_songs;
}
std::string Note() {
    std::lock_guard<std::mutex> l(g_lock);
    return g_note;
}
void Request(Ask what, int value) {
    std::lock_guard<std::mutex> l(g_lock);
    g_ask = what, g_value = value;
}

}  // namespace ds2coop::music
