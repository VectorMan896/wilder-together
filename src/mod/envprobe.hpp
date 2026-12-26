#pragma once
// Destroyed environment (issue #9), step 1: a log-only probe. Every destructible thing in Decima has the engine's
// Destructibility component; its MsgEntityDie handler (0x1D5770, in its message table at 0x41C5E08; it sets +0x7C
// "dead") runs when one is destroyed. The probe logs each one: the component's owner (class, its GUID at +0x10, its
// resource's class and GUID through +0x68, its position), so two players' logs show whether a prop (a cactus) dies
// through it and whether its GUID is the same in both worlds: what a world-event message keyed like the pick-ups
// needs. Reads only; capped.

namespace ds2coop::envprobe {

// Start-up thread, before hooks::EnableAll.
void Install();

}  // namespace ds2coop::envprobe
