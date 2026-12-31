#pragma once
// Where the mod keeps its files: one folder, "ds2coop", next to DS2.exe (the owner, 2026-12-30: only version.dll and that
// folder beside the game). Older builds put each file beside the game itself: MoveIn takes those along.
#include <string>
#include <vector>

namespace ds2coop::files {

std::wstring GameFolder();                    // the folder of the mod DLL, no slash at the end
std::wstring Folder();                        // GameFolder()\ds2coop
std::wstring Path(const std::wstring& name);  // Folder()\name

// Start-up, before any of the files is read: makes `to` and moves the files older builds left in `from` (ds2coop.ini,
// ds2coop-*.txt, the .cargo files, the logs...) into it. A file `to` has already is never replaced: the old one stays.
// The launcher's files (.exe, .wt-*) are the launcher's to move. `notes`: lines for the log, which is not open yet.
// False: a file could not be brought over, so the mod must not start (it would begin with empty settings or lists).
bool MoveIn(const std::wstring& from, const std::wstring& to, std::vector<std::string>* notes);

}  // namespace ds2coop::files
