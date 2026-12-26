#pragma once
// The F12 menu's Tests tab (the owner, 2026-12-14: "a tab for the tests list with auto check or manual check boxes").
// The list is docs/re/log-coverage.md, compiled in (testlist.inc, made by tools/test_night.py --cpp). A test is
// ticked by itself once every log line it waits for was written in this run ("seen in the log": the test ran, not
// that it passed); each also has a box the player ticks and a comment, kept in ds2coop-tests.txt next to the game.
#include <string>
#include <vector>

namespace ds2coop::testlist {

struct Row {
    std::string title, todo, proof;
    int lines = 0, seen = 0;  // the log lines it waits for, and how many were written this run
    bool ticked = false;      // the player's own box
    std::string note;         // the player's comment
};

// Start-up: hooks the log (every line is matched from then on) and reads the ticks.
void Install();
std::vector<Row> Rows();             // menu thread
void SetTicked(int i, bool on);      // menu thread: saved at once
void ClearTicks();
// Menu thread: the player's comment on test i (empty: none), saved at once and written to the log (so it reaches the
// host with the guest's logs).
void SetNote(int i, const std::string& note);

}  // namespace ds2coop::testlist
