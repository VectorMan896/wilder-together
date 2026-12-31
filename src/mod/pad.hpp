#pragma once
// The controller's buttons, for the powers (pad_rules.hpp). One hook on the function that fills the game's own button list, for every kind of
// controller: docs/re/controller-input.md.
namespace ds2coop::pad {
void Install();   // start-up thread
bool Ready();     // the buttons are read
bool Used();      // the last press was on a controller, not on the keyboard
void KeyPressed();  // window thread
}  // namespace ds2coop::pad
