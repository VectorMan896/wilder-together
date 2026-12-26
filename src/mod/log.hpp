#pragma once
#include <string>
// ds2coop.log next to the mod DLL. Thread-safe; each line gets a time stamp and is flushed.

namespace ds2coop::log {

// Starts this run's log in `dir` (made if missing) as ds2coop-run-YYYY-MM-DD-HH-MM-SS.log, named by when the run
// started: the newest file there is always the current run (the owner, 2026-12-11: one place to look). A `legacy`
// ds2coop.log left by an older build moves in first, named by when it was last written. Only the newest kKeptRuns
// stay. Returns false if the file could not be made.
bool Open(const wchar_t* legacy, const wchar_t* dir, const wchar_t* tag = L"");
inline constexpr int kKeptRuns = 20;
// This run's log file name (no folder), empty before Open.
std::wstring CurrentName();
void Write(const char* fmt, ...);
// The same without flushing (busy loggers: the play-session trace); the next Write or Flush writes it out.
void WriteQuiet(const char* fmt, ...);
void Flush();
// Called with each line's text (after its time stamp), inside the log's lock: it must not log. One watcher (the
// F12 Tests tab, testlist.cpp); null to stop.
void SetLineWatcher(void (*watch)(const char* line));
void Close();

}  // namespace ds2coop::log

#define LOG(...) ::ds2coop::log::Write(__VA_ARGS__)
