#pragma once
// The game's own error dialog, used for the mod's messages, and its network errors kept off the screen.
// DSUINetworkErrorController ([0x619C878] +0xC0, update 0x145BCA0 (this, f32 dt)) shows the text at +0x10 (a network
// error) or +0x18 (a sign-in error): as a dialog when +0x24 is set, after the countdown +0x28, or as a toast (+0x22,
// +0x23 set: none). +0x20 / +0x21: that text is in the dialog now; the dialog's OK (0x145BA10) clears the text and the
// flag. The detour drops the game's texts and runs the update only to open a text of ours.
#include <string>

namespace ds2coop::notice {

// Start-up thread, after hooks::Init and before game::Resolve: the game's first sign-in fails during the 18 s address
// scan, and the message was up before the other hooks (2026-12-19 22:09). hide_errors: the game's texts are dropped.
// welcome: news.hpp shows once per text.
void Install(bool hide_errors, bool welcome);
// The switch in the co-op menu; on shows a text not seen yet.
void SetWelcome(bool on);
// Any thread: a message in the game's dialog, once the player walks around freely (no menu, scene or load).
void Show(const std::string& text);

}  // namespace ds2coop::notice
