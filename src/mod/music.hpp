#pragma once
// The game's own music player (docs/re/music-player.md): what plays now, and starting, pausing and stopping a song of the
// player's own list; and "Listen together", which follows another player's songs (net/music.hpp has the rules).
#include <string>
#include <vector>

namespace ds2coop::music {

struct Song {
    int number = 0;   // the game's own, the same on every PC
    int seconds = 0;  // its length
    std::string title, artist;
};
enum class State { none, playing, paused, silenced };  // silenced: by the game itself, as in a fight or a scene
struct Now {
    State state = State::none;
    int number = 0;
    int seconds = 0;  // played so far
};
enum class Ask { none, play, pause, resume, stop, seek };

void Tick();                        // game thread, each frame
void Loading();                     // game thread, each frame of a load instead
void SetTogether(bool on);          // any thread: the setting
// Any thread.
Now Playing();
std::vector<Song> Songs();          // those this player has unlocked
std::string Note();                 // how the last request went, for the player
void Request(Ask what, int value = 0);  // play: the song's number; seek: the second

}  // namespace ds2coop::music
