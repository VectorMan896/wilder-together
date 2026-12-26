#pragma once
// The co-op menu drawn inside the game's own frames (docs/re/ingame-overlay-spec.md, stage 2): Dear ImGui on the
// game's DX12 swapchain. overlay_key (Delete) opens it once the game's swapchain has been seen; if it is off or cannot
// start, the key opens the separate co-op window as before (overlay.cpp), which also runs every action.
//
// Drawn in dxgi.dll's Present (gfxlog.cpp hooks it), the last step before the image goes out: after Streamline and
// any frame generation, so the menu is on every shown frame. Its commands go to the queue the swapchain was made with
// (caught when the game makes it). The party HUD can draw with the menu closed.
// While it is open the game gets no mouse or keyboard (its window messages and raw input are kept from it); a
// controller still reaches the game. Off with ingame_menu=0 in ds2coop.ini.

#include <windows.h>
#include <unknwn.h>

namespace ds2coop::ingame {

// Start-up thread, before gfxlog::Install.
void Install(bool on);

// Whether the menu can open: on, not failed, and a swapchain of the game with a known D3D12 queue presented.
bool Ready();
bool Visible();
// The overlay thread, on overlay_key: opens or closes the menu.
void Toggle();

// ---- called from gfxlog's hooks ----
// A swapchain was made (IDXGIFactory::CreateSwapChain / CreateSwapChainForHwnd): `device` is its queue for D3D12.
void NoteSwapchain(void* chain, IUnknown* device);
// dxgi.dll's Present / Present1, before the original. `chain` is an IDXGISwapChain*.
void OnPresent(void* chain, UINT flags);
// ResizeBuffers / ResizeBuffers1, before the original: the GPU is let finish with the back buffers.
void BeforeResize(void* chain);
// The game window's procedure, first: true when the menu took the message (*result is the answer).
bool OnMessage(HWND w, UINT msg, WPARAM wp, LPARAM lp, LRESULT* result);

}  // namespace ds2coop::ingame
