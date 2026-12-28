#pragma once
// Stage 0 of the in-game overlay (docs/re/ingame-overlay-spec.md section 4): loggers only, nothing drawn, nothing
// changed. Every hook calls straight through to the original.
//   [gfx]   DXGI Present / Present1 / ResizeBuffers: the swapchain (size, format, buffers, fullscreen, HDR output),
//           who calls Present (the game, Streamline, a frame generation swapchain), present counts; the modules that
//           also draw over the game (Steam overlay, RTSS, ReShade, frame generation) when the first present is seen.
//   [input] the game window's messages (a call-through window procedure) and raw input reads, per 10 s and per thread.
//   [ui]    the game's own toast messages (the function every toast goes through): text, arguments, caller.
// Off with overlay_log=0 in ds2coop.ini.

namespace ds2coop::gfxlog {

// Start-up thread, after hooks::Init and game::Resolve, before hooks::EnableAll. Starts its own log thread. The hooks
// also serve the menu in the game (ingame.cpp: swapchain creation, Present, resizes, the game window's messages);
// `log` false (overlay_log=0) keeps them quiet.
void Install(bool log);
// Start-up thread, before game::Resolve and its 20 to 30 s: on Linux the game had made its swapchain by the end of them in five of six
// starts, and the menu in the game never found its queue (logs of 2026-12-28). From here on its making is seen.
void WatchSwapchains();
void SampleBackground(unsigned long long now);

}  // namespace ds2coop::gfxlog
