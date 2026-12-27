#pragma once
// Listen together (docs/re/music-player.md): one player's song plays for the others who switched it on. Whoever started a
// song last leads; the others' games follow with their own music player, as far as the game allows music there.
// One message, a player's own music as it is now, sent when it changes and every kMusicRepeatMs, relayed by the host:
//   [0] 40  [1] state  [2..3] seconds u16  [4..7] seq u32  [8..11] turn u32 (0: does not take part or never led)
//   Without a song the seconds hold why (MusicHears); builds before that say 0.
//   [12..15] start u32 (goes up at each song that starts)  [16..19] song number i32  [20] title length  [21..84] title
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <vector>

namespace ds2coop::net {

inline constexpr std::uint8_t kMsgMusic = 40;
inline constexpr std::size_t kMusicTitle = 64, kMusicSize = 21 + kMusicTitle;
inline constexpr std::uint64_t kMusicMinMs = 250, kMusicRepeatMs = 2000;

enum class MusicState : std::uint8_t { none, playing, paused, silenced };  // silenced: by the game, never sent

// Of a player who plays nothing: whether a song of yours can start there.
enum MusicHears : std::uint16_t { kHearsOff = 0, kHearsOn = 1, kHearsNotNow = 3 };  // off or an older build; on; the game allows no music there now

struct Music {
    MusicState state = MusicState::none;
    std::uint16_t seconds = 0;
    std::uint32_t seq = 0, turn = 0, start = 0;
    std::int32_t number = 0;
    std::string title;
    bool SameAs(const Music& o) const {  // the seconds go on by themselves
        return state == o.state && turn == o.turn && start == o.start && number == o.number && title == o.title;
    }
};

inline std::vector<std::uint8_t> EncodeMusic(const Music& m) {
    std::vector<std::uint8_t> b(kMusicSize);
    std::size_t n = (std::min)(m.title.size(), kMusicTitle);
    while (n && n < m.title.size() && (static_cast<std::uint8_t>(m.title[n]) & 0xC0) == 0x80) --n;  // no half letter at the cut
    b[0] = kMsgMusic, b[1] = static_cast<std::uint8_t>(m.state), b[20] = static_cast<std::uint8_t>(n);
    std::memcpy(&b[2], &m.seconds, 2);
    std::memcpy(&b[4], &m.seq, 4);
    std::memcpy(&b[8], &m.turn, 4);
    std::memcpy(&b[12], &m.start, 4);
    std::memcpy(&b[16], &m.number, 4);
    std::memcpy(&b[21], m.title.data(), n);
    for (std::size_t i = 21; i < 21 + n; ++i)  // the reader refuses these
        if (b[i] < 0x20) b[i] = ' ';
        else if (b[i] == '<' || b[i] == '>') b[i] = b[i] == '<' ? '(' : ')';
    return b;
}
inline bool DecodeMusic(std::span<const std::uint8_t> b, Music* out) {
    if (b.size() != kMusicSize || b[0] != kMsgMusic || b[1] > static_cast<std::uint8_t>(MusicState::paused) || b[20] > kMusicTitle) return false;
    Music m;
    m.state = static_cast<MusicState>(b[1]);
    std::memcpy(&m.seconds, &b[2], 2);
    std::memcpy(&m.seq, &b[4], 4);
    std::memcpy(&m.turn, &b[8], 4);
    std::memcpy(&m.start, &b[12], 4);
    std::memcpy(&m.number, &b[16], 4);
    m.title.assign(reinterpret_cast<const char*>(&b[21]), b[20]);
    if (m.number < 0 || (m.state != MusicState::none && !m.number)) return false;
    for (const char c : m.title)
        if (static_cast<std::uint8_t>(c) < 0x20 || c == '<' || c == '>') return false;  // the feed reads tags
    *out = std::move(m);
    return true;
}

class ListenTogether {
public:
    static constexpr int kPlayers = 4;
    static constexpr std::uint64_t kSettleMs = 3000;  // after switching on or a load: the others' music comes first
    static constexpr std::uint64_t kHoldMs = 700;     // the pause menu pauses a song for a moment before it silences it
    static constexpr std::uint64_t kSoundMs = 1000;   // a song's sound may come a moment after the song
    static constexpr std::uint64_t kStartMs = 6000;   // how long a start we asked for may take
    struct Mine {
        MusicState state = MusicState::none;
        int number = 0, seconds = 0, length = 0;
        bool allowed = true;  // the game would start a song now
        unsigned sound = 0;   // the sound engine's number for the song's sound: a new one at each start, the same after a pause
    };
    enum class Do { nothing, play, pause, resume, stop };
    struct Step {
        Do act = Do::nothing;
        int number = 0;    // play
        int tell = -1;     // the player whose new song the feed names
        bool locked = false;  // this player does not have it
        int leader = -1;   // -1: nobody, or you
    };

    // The world was loaded again: a leader's song is taken up anew.
    void Loaded() { on_ = 0; }
    // Switched off. The starts count on: the others know the last one, and a song after this must not look like it.
    void Off() {
        const std::uint32_t start = start_;
        *this = {};
        start_ = start;
    }

    // `others[p]`: player p's newest, null when not there or p is you. `has(number)`: whether you have that song.
    template <class Has>
    Step Tick(std::uint64_t now, int me, const Mine& mine, const std::array<const Music*, kPlayers>& others, Has has) {
        Step step;
        std::uint32_t top = turn_;
        int leader = turn_ ? me : -1;
        for (int p = 0; p < kPlayers; ++p) {
            if (p == me || !others[p] || !others[p]->turn) continue;
            if (others[p]->turn > top || (others[p]->turn == top && (leader < 0 || p < leader))) top = others[p]->turn, leader = p;
        }
        if (!on_) on_ = now, by_ = -1, followed_ = false, prev_ = {}, hold_ = 0, first_ = true;
        if (now - on_ < kSettleMs) return step;

        if (by_ >= 0 && (!others[by_] || !others[by_]->turn)) by_ = -1;  // they left or switched it off: their count may begin again

        // A song of your own game that began since the last look. Not by its seconds: they jump back after the game silenced it.
        const bool playing = mine.state == MusicState::playing;
        const bool began = playing && mine.number && (mine.number != prev_.number || (mine.sound && prev_.sound && mine.sound != prev_.sound && now - began_ > kSoundMs));
        bool own_next = false;
        if (began) {
            ++start_;
            began_ = now;
            const bool asked = mine.number == asked_ && now < asked_until_;
            const bool ran_out = prev_.number && prev_.length > 0 && prev_.seconds + 5 >= prev_.length && now - played_ < kStartMs;
            const bool leads = leader == me;
            if (asked) asked_ = 0;
            else if (leader >= 0 && !leads && (first_ || (followed_ && ran_out))) own_next = followed_;  // not your choice of a song
            else if (!leads) turn_ = top + 1, leader = me, followed_ = false;
        }
        first_ = false;
        if (playing) played_ = now;
        if (mine.number && mine.number != prev_.number) prev_ = mine;
        else if (mine.seconds > 0) prev_.seconds = mine.seconds;
        if (mine.sound) prev_.sound = mine.sound;

        // What the others are told: a pause or an end only once it lasts.
        if (playing) {
            hold_ = 0, told_ = MusicState::playing, told_number_ = mine.number;
        } else if (mine.state == MusicState::silenced) {
            hold_ = 0;
        } else if (told_ != mine.state) {
            if (!hold_) hold_ = now;
            if (now - hold_ >= kHoldMs) told_ = mine.state, hold_ = 0;
        }

        if (leader < 0 || leader == me) return step;
        const Music& l = *others[leader];
        step.leader = leader;
        if (by_ != leader || by_start_ != l.start) {
            if (l.state == MusicState::none) {
                by_ = leader, by_start_ = l.start, applied_ = l.state;
                if (followed_ && mine.state != MusicState::none) step.act = Do::stop;
                followed_ = false;
                return step;
            }
            if (l.state != MusicState::playing) {  // joined while it is paused: from when it goes on
                if (own_next) step.act = Do::stop;
                return step;
            }
            const bool have = has(l.number);
            if (told_of_ != leader || told_song_ != l.number) told_of_ = leader, told_song_ = l.number, step.tell = leader, step.locked = !have;
            if (!have) {
                by_ = leader, by_start_ = l.start, applied_ = l.state;
                if (followed_ && playing) step.act = Do::stop;
                followed_ = false;
            } else if (playing && mine.number == l.number && Near(mine.seconds, l.seconds)) {
                by_ = leader, by_start_ = l.start, applied_ = l.state, followed_ = true;
            } else if (mine.allowed) {
                by_ = leader, by_start_ = l.start, applied_ = l.state, followed_ = true;
                step.act = Do::play, step.number = asked_ = l.number, asked_until_ = now + kStartMs;
            }
            return step;
        }
        if (own_next) {  // the followed song ran out here first: wait for the leader's next one
            step.act = Do::stop;
            return step;
        }
        if (l.state != applied_ && mine.state != MusicState::silenced) {
            applied_ = l.state;
            if (!followed_) return step;
            if (l.state == MusicState::paused && playing) step.act = Do::pause;
            if (l.state == MusicState::playing && mine.state == MusicState::paused) step.act = Do::resume;
            if (l.state == MusicState::none && mine.state != MusicState::none) step.act = Do::stop;
        }
        return step;
    }

    // Your music for the others; seq and title are the caller's.
    Music Out(const Mine& mine) const {
        Music m;
        m.turn = turn_, m.start = start_;
        m.state = told_, m.number = told_ == MusicState::none ? 0 : told_number_;
        m.seconds = m.state != MusicState::none ? static_cast<std::uint16_t>(std::clamp(mine.seconds, 0, 0xFFFF)) : mine.allowed ? kHearsOn : kHearsNotNow;
        return m;
    }

private:
    static bool Near(int a, int b) { return a - b <= 5 && b - a <= 5; }

    std::uint64_t on_ = 0, hold_ = 0, asked_until_ = 0, played_ = 0, began_ = 0;
    std::uint32_t turn_ = 0, start_ = 0, by_start_ = 0;
    int asked_ = 0, by_ = -1, told_number_ = 0, told_of_ = -1, told_song_ = 0;
    bool followed_ = false, first_ = true;
    MusicState told_ = MusicState::none, applied_ = MusicState::none;
    Mine prev_;
};

}  // namespace ds2coop::net
