#pragma once
// The mod's per-frame tick on the game thread. It rides the game's "simulation start" latency marker
// (NxLowLatencyImpl::SetMarker with marker 0): the probe in the first play tests found it called once per frame,
// at the frame rate, always on the game's main thread (docs/reverse-engineering.md, "The frame tick").

namespace ds2coop::frame {

// Creates the hook (hooks::Init must have run; hooks::EnableAll turns it on). False if the address is missing.
// `debug_keys`: the test hotkeys (ds2coop.ini debug_keys).
bool Install(bool debug_keys);

}  // namespace ds2coop::frame
