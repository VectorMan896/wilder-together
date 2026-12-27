#pragma once
// Crash logger: when code outside the mod faults, or any code and nobody catches it (access violation, illegal instruction, stack overflow...), logs
// where (module+offset), the registers and the return addresses on its stack, and writes one minidump per game run
// into ds2coop-logs. The game wrote no dump of its own for the 2026-12-10 11:11 crash, so this is our only trace.

#include <string>

namespace ds2coop::crashlog {

// Start-up thread, once. `dir`: the folder for the dump (created if missing). Also starts the freeze watch.
void Install(const std::wstring& dir);

// Freeze watch (2026-12-10: a guest's game froze with no fault, so no dump): the mod's frame tick and the game's
// Present each say they ran. When neither has for 10 s (after the first frame; Present keeps going on loading
// screens, so a load is not a freeze), the stacks of the two threads are logged and one hang dump is written per run
// (ds2coop-hang-YYYY-MM-DD-HH-MM-SS.dmp, all threads). Logged again only after the game recovers.
void NoteFrame();    // game thread, every frame
void NotePresent();  // the thread that presents, every Present

}  // namespace ds2coop::crashlog
