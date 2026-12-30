#pragma once
// Two editions of the same code (the owner, 2026-12-26). The players' one (cmake -DDS2COOP_PUBLIC=ON) has no debug tools: no Debug & testing tab,
// no try-out sliders, no debug keys. Both have the same build id, so they play together. publish.mjs takes only a DLL with the public mark.
namespace ds2coop {
#ifdef DS2COOP_PUBLIC
inline constexpr bool kDevTools = false;
inline constexpr char kEdition[] = "ds2coop-edition:public";
#else
inline constexpr bool kDevTools = true;
inline constexpr char kEdition[] = "ds2coop-edition:dev";
#endif
// The first story orders shared (own linked cargo for everyone, the long first scene together, each player's own finish of "Return Home"): in
// the players' edition too (the owner, 2026-12-30). false: the players' one goes back to what c5ac6ed did.
inline constexpr bool kSharedStory = true;
}  // namespace ds2coop
