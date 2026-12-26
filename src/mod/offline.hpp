#pragma once
// The game's own online system, kept off (block_online=1): other porters' structures, likes, signs and orders come from
// the game's servers through DSNetLoginManager (global 0x619C290; its state byte +8 is 3 when signed in, 6 after an
// error). Every sign-in starts in one function (0xB832B0: title screen, menu, after a load, the retry timer). It is
// stopped there, as the game itself stops when the platform says no: the state stays 0, so nothing is asked of the
// servers, no sign-in fails and no network error is raised. The menu's "can sign in" (0x14C9580) answers no.
// Its error messages are kept off the screen by notice.cpp. The label "Offline" reads Wilder Together, in orange (the
// English text only; the text getter 0x26F04A0).
// The co-op host shares the placed structures instead (constructprobe.cpp).
namespace ds2coop::offline {

// Start-up thread, before hooks::EnableAll.
void Install(bool on);

}  // namespace ds2coop::offline
