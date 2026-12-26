#pragma once
// Scans and carried cargo (issue #39), step 1: a log-only probe (docs/re/scan-cargo.md). A MULE's cargo shows in an
// Odradek scan though it is carried, while a partner's (display copies, outside every baggage index) does not. The
// probe hooks the baggage manager's range query (0x11CE200, ~30 callers) and, for 3 s after each of your scans, logs
// every call: the caller, its flags, how many pieces it found, and for each piece whether it sits in a carrier slot.
// Scanning near a MULE that carries cargo then shows which caller is the scan and which flags let carried cargo in.

namespace ds2coop::scanprobe {

// Start-up thread, before hooks::EnableAll.
void Install();
// Game thread, each frame: the local player's scan counter (frame.cpp, game::CountScans).
void NoteScans(unsigned scans);

}  // namespace ds2coop::scanprobe
