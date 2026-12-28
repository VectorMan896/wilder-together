#include "mod/gfxlog.hpp"
#include "mod/pairfocus.hpp"
#include "mod/session.hpp"

#include <windows.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <intrin.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>

#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/crashlog.hpp"
#include "mod/ingame.hpp"
#include "mod/log.hpp"

namespace ds2coop::gfxlog {
namespace {

// ---- Addresses to names ----

std::string Where(const void* at) {
    HMODULE m = nullptr;
    if (!at || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   static_cast<LPCWSTR>(at), &m) ||
        !m) {
        char b[32];
        std::snprintf(b, sizeof(b), "%p", at);
        return b;
    }
    char path[MAX_PATH];
    const DWORD n = GetModuleFileNameA(m, path, MAX_PATH);
    std::string name(path, n);
    name = name.substr(name.find_last_of("\\/") + 1);
    char b[48];
    std::snprintf(b, sizeof(b), "+0x%llX",
                  static_cast<unsigned long long>(static_cast<const char*>(at) - reinterpret_cast<const char*>(m)));
    return name + b;
}

const char* FormatName(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_R8G8B8A8_UNORM: return "R8G8B8A8_UNORM";
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return "R8G8B8A8_UNORM_SRGB";
        case DXGI_FORMAT_B8G8R8A8_UNORM: return "B8G8R8A8_UNORM";
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return "B8G8R8A8_UNORM_SRGB";
        case DXGI_FORMAT_R10G10B10A2_UNORM: return "R10G10B10A2_UNORM (HDR10)";
        case DXGI_FORMAT_R16G16B16A16_FLOAT: return "R16G16B16A16_FLOAT (scRGB)";
        default: return "other";
    }
}

// ---- [gfx]: the present hooks (the present thread: counters only, plus one description per new swapchain) ----

using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using Present1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
using ResizeFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
using Resize1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain3*, UINT, UINT, UINT, DXGI_FORMAT, UINT, const UINT*,
                                               IUnknown* const*);
using CreateFn = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**);
using CreateHwndFn = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
                                                  const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**);
Resize1Fn g_resize1 = nullptr;
CreateFn g_create = nullptr;
CreateHwndFn g_create_hwnd = nullptr;
bool g_log = true;  // overlay_log: the [gfx] / [input] / [ui] lines (the hooks also serve the menu in the game)
PresentFn g_present = nullptr;
Present1Fn g_present1 = nullptr;
ResizeFn g_resize = nullptr;

std::atomic<std::uint64_t> g_presents{0}, g_presents1{0}, g_resizes{0};
std::atomic<void*> g_chain{nullptr};    // the last swapchain presented
std::atomic<void*> g_caller{nullptr};   // the last return address into Present / Present1
std::atomic<std::uint64_t> g_caller_changes{0};
std::atomic<DWORD> g_present_thread{0};
std::atomic<std::uint32_t> g_sync_flags{0};  // sync interval << 16 | present flags, last seen
std::atomic<bool> g_redescribe{true};

struct Description {
    bool valid = false;
    void* chain = nullptr;
    void* vtable = nullptr;
    HWND window = nullptr;
    UINT width = 0, height = 0, buffers = 0, swap_effect = 0, flags = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    BOOL fullscreen = FALSE;
    bool have_output = false;
    DXGI_COLOR_SPACE_TYPE output_space = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    float max_nits = 0;
    std::uint64_t serial = 0;  // bumped on each new description
};
SRWLOCK g_desc_lock = SRWLOCK_INIT;
Description g_desc;

// On the present thread (the swapchain is alive here): sizes, format, fullscreen and the output's colour space.
void Describe(IDXGISwapChain* sc) {
    Description d;
    d.valid = true;
    d.chain = sc;
    d.vtable = *reinterpret_cast<void**>(sc);
    DXGI_SWAP_CHAIN_DESC sd{};
    if (SUCCEEDED(sc->GetDesc(&sd))) {
        d.window = sd.OutputWindow;
        d.width = sd.BufferDesc.Width, d.height = sd.BufferDesc.Height;
        d.buffers = sd.BufferCount, d.format = sd.BufferDesc.Format;
        d.swap_effect = sd.SwapEffect, d.flags = sd.Flags;
    }
    sc->GetFullscreenState(&d.fullscreen, nullptr);
    IDXGIOutput* out = nullptr;
    if (SUCCEEDED(sc->GetContainingOutput(&out)) && out) {
        IDXGIOutput6* out6 = nullptr;
        if (SUCCEEDED(out->QueryInterface(__uuidof(IDXGIOutput6), reinterpret_cast<void**>(&out6))) && out6) {
            DXGI_OUTPUT_DESC1 od{};
            if (SUCCEEDED(out6->GetDesc1(&od))) d.have_output = true, d.output_space = od.ColorSpace, d.max_nits = od.MaxLuminance;
            out6->Release();
        }
        out->Release();
    }
    AcquireSRWLockExclusive(&g_desc_lock);
    d.serial = g_desc.serial + 1;
    g_desc = d;
    ReleaseSRWLockExclusive(&g_desc_lock);
}

void Note(IDXGISwapChain* sc, UINT sync, UINT flags, void* caller) {
    g_present_thread.store(GetCurrentThreadId(), std::memory_order_relaxed);
    g_sync_flags.store(sync << 16 | (flags & 0xFFFF), std::memory_order_relaxed);
    if (g_caller.exchange(caller, std::memory_order_relaxed) != caller) g_caller_changes.fetch_add(1, std::memory_order_relaxed);
    const bool test_only = (flags & DXGI_PRESENT_TEST) != 0;
    if (!test_only && (g_chain.exchange(sc, std::memory_order_relaxed) != sc || g_redescribe.exchange(false))) Describe(sc);
}

HRESULT STDMETHODCALLTYPE PresentDetour(IDXGISwapChain* sc, UINT sync, UINT flags) {
    g_presents.fetch_add(1, std::memory_order_relaxed);
    crashlog::NotePresent();
    Note(sc, sync, flags, _ReturnAddress());
    ingame::OnPresent(sc, flags);
    return g_present(sc, sync, flags);
}

HRESULT STDMETHODCALLTYPE Present1Detour(IDXGISwapChain1* sc, UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* p) {
    g_presents1.fetch_add(1, std::memory_order_relaxed);
    crashlog::NotePresent();
    Note(sc, sync, flags, _ReturnAddress());
    ingame::OnPresent(sc, flags);
    return g_present1(sc, sync, flags, p);
}

HRESULT STDMETHODCALLTYPE ResizeDetour(IDXGISwapChain* sc, UINT count, UINT w, UINT h, DXGI_FORMAT fmt, UINT flags) {
    ingame::BeforeResize(sc);
    const HRESULT hr = g_resize(sc, count, w, h, fmt, flags);
    const std::uint64_t n = g_resizes.fetch_add(1) + 1;
    g_redescribe.store(true);
    if (n <= 50)
        LOG("[gfx] ResizeBuffers #%llu on swapchain %p from %s (thread %lu): %u buffers, %ux%u, format %d, flags 0x%X: "
            "0x%08lX", static_cast<unsigned long long>(n), static_cast<void*>(sc), Where(_ReturnAddress()).c_str(),
            GetCurrentThreadId(), count, w, h, static_cast<int>(fmt), flags, static_cast<unsigned long>(hr));
    return hr;
}

HRESULT STDMETHODCALLTYPE Resize1Detour(IDXGISwapChain3* sc, UINT count, UINT w, UINT h, DXGI_FORMAT fmt, UINT flags,
                                        const UINT* masks, IUnknown* const* queues) {
    ingame::BeforeResize(sc);
    g_redescribe.store(true);
    const std::uint64_t n = g_resizes.fetch_add(1) + 1;
    if (n <= 50 && g_log) LOG("[gfx] ResizeBuffers1 #%llu on swapchain %p: %u buffers, %ux%u", static_cast<unsigned long long>(n),
                              static_cast<void*>(sc), count, w, h);
    return g_resize1(sc, count, w, h, fmt, flags, masks, queues);
}

// Swapchains made: the D3D12 queue each is made with (the menu in the game draws on it).
HRESULT STDMETHODCALLTYPE CreateDetour(IDXGIFactory* f, IUnknown* dev, DXGI_SWAP_CHAIN_DESC* d, IDXGISwapChain** out) {
    const HRESULT hr = g_create(f, dev, d, out);
    if (SUCCEEDED(hr) && out && *out) ingame::NoteSwapchain(*out, dev);
    return hr;
}

HRESULT STDMETHODCALLTYPE CreateHwndDetour(IDXGIFactory2* f, IUnknown* dev, HWND w, const DXGI_SWAP_CHAIN_DESC1* d,
                                           const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fs, IDXGIOutput* o, IDXGISwapChain1** out) {
    const HRESULT hr = g_create_hwnd(f, dev, w, d, fs, o, out);
    if (SUCCEEDED(hr) && out && *out) ingame::NoteSwapchain(*out, dev);
    return hr;
}

// The DXGI swapchain functions: from a swapchain of our own (WARP: no GPU driver involved, a hidden window of ours),
// released at once. dxgi.dll's swapchain class serves the game's swapchain too, whichever API made it.
bool FindSwapchainFunctions(void** present, void** present1, void** resize, void** resize1, void** create_fn,
                            void** create_hwnd) {
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"ds2coop_gfx_probe";
    RegisterClassExW(&wc);
    HWND w = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, nullptr, nullptr,
                             wc.hInstance, nullptr);
    if (!w) return false;
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Width = 64, sd.BufferDesc.Height = 64;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = w;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    IDXGISwapChain* sc = nullptr;
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    // d3d11.dll by name at run time: the proxy DLL itself imports nothing new (it is loaded before the game starts).
    HMODULE d3d11 = LoadLibraryW(L"d3d11.dll");
    const auto create = d3d11 ? reinterpret_cast<PFN_D3D11_CREATE_DEVICE_AND_SWAP_CHAIN>(
                                    GetProcAddress(d3d11, "D3D11CreateDeviceAndSwapChain"))
                              : nullptr;
    HRESULT hr = create ? create(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &sd, &sc,
                                 &dev, nullptr, &ctx)
                        : E_NOINTERFACE;
    bool ok = SUCCEEDED(hr) && sc;
    if (ok) {
        void** vt = *reinterpret_cast<void***>(sc);
        *present = vt[8], *resize = vt[13];
        IDXGISwapChain1* sc1 = nullptr;
        if (SUCCEEDED(sc->QueryInterface(__uuidof(IDXGISwapChain1), reinterpret_cast<void**>(&sc1))) && sc1) {
            *present1 = (*reinterpret_cast<void***>(sc1))[22];
            sc1->Release();
        }
        IDXGISwapChain3* sc3 = nullptr;
        if (SUCCEEDED(sc->QueryInterface(__uuidof(IDXGISwapChain3), reinterpret_cast<void**>(&sc3))) && sc3) {
            *resize1 = (*reinterpret_cast<void***>(sc3))[39];
            sc3->Release();
        }
        IDXGIFactory2* f = nullptr;  // the factory class dxgi.dll makes for every API
        if (SUCCEEDED(sc->GetParent(__uuidof(IDXGIFactory2), reinterpret_cast<void**>(&f))) && f) {
            void** fv = *reinterpret_cast<void***>(f);
            *create_fn = fv[10], *create_hwnd = fv[15];
            f->Release();
        }
    } else {
        LOG("[gfx] a probe swapchain could not be made (0x%08lX): no present log", static_cast<unsigned long>(hr));
    }
    if (sc) sc->Release();
    if (ctx) ctx->Release();
    if (dev) dev->Release();
    DestroyWindow(w);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return ok;
}

// ---- [input] ----

std::atomic<std::uint64_t> g_in_input{0}, g_in_key{0}, g_in_char{0}, g_in_move{0}, g_in_button{0}, g_in_other{0};
std::atomic<DWORD> g_wndproc_thread{0};
std::atomic<std::uint64_t> g_raw_data{0}, g_raw_buffer{0};
std::atomic<DWORD> g_raw_data_thread{0}, g_raw_buffer_thread{0};
WNDPROC g_old_proc = nullptr;
bool g_proc_unicode = true;

// Only two windows started together by the local test runner share this property.
// Only test a handoff from recent unpaused gameplay. Never close an existing menu.
std::atomic<ULONGLONG> g_background_since{0}, g_playing_at{0};
std::atomic<HWND> g_game_window{nullptr}, g_test_window{nullptr};
std::atomic<UINT> g_end_pair{0};  // registered before publishing the test window
thread_local HWND g_switch_target = nullptr;
thread_local ULONGLONG g_switch_at = 0;

const wchar_t* PairProperty() {
    static const std::wstring prop = [] {
        wchar_t id[33]{};
        if (GetEnvironmentVariableW(L"WT_LOCAL_PAIR", id, 33) != 32 ||
            std::wcsspn(id, L"0123456789abcdef") != 32) return std::wstring{};
        return std::wstring(L"WilderTogether.Test.") + id;
    }();
    return prop.c_str();
}

BOOL CALLBACK FindPair(HWND w, LPARAM param) {
    if (!IsWindowVisible(w) || IsIconic(w) || !GetPropW(w, PairProperty())) return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    if (!pid || pid == GetCurrentProcessId()) return TRUE;
    *reinterpret_cast<HWND*>(param) = w;
    return FALSE;
}

bool SwitchingCopies(HWND w, LPARAM thread) {
    if (!thread || !*PairProperty() || !GetPropW(w, PairProperty()) || !IsWindowVisible(w) || IsIconic(w)) return false;
    HWND found = nullptr;
    EnumThreadWindows(static_cast<DWORD>(thread), FindPair, reinterpret_cast<LPARAM>(&found));
    return found != nullptr;
}

bool FreshGameplay() {
    const auto at = g_playing_at.load();
    return pairfocus::Recent(GetTickCount64(), at);
}

// Window thread only. Keep releases inside the DS2 window procedure so a
// focus change cannot release Alt in the shell or in the receiving application.
thread_local pairfocus::AltState s_alt;
thread_local HANDLE s_alt_device[2]{};
thread_local const RAWINPUT* s_release = nullptr;
thread_local HRAWINPUT s_game_packet = nullptr;

// What the game holds, by raw packets and by window messages (it may use either). Window thread only.
thread_local pairfocus::HeldInput s_held_raw, s_held_msg;

unsigned RawKey(const RAWKEYBOARD& k) { return (k.VKey & 0xFFu) | ((k.Flags & RI_KEY_E0) ? 256u : 0u); }
unsigned MsgKey(WPARAM wp, LPARAM lp) { return static_cast<unsigned>(wp & 0xFF) | ((lp & (1ll << 24)) ? 256u : 0u); }
bool KeyMessage(UINT msg) { return msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN || msg == WM_KEYUP || msg == WM_SYSKEYUP; }
unsigned MsgButton(UINT msg, bool up) {
    if (msg == UINT(up ? WM_LBUTTONUP : WM_LBUTTONDOWN) || (!up && msg == WM_LBUTTONDBLCLK)) return 1;
    if (msg == UINT(up ? WM_RBUTTONUP : WM_RBUTTONDOWN) || (!up && msg == WM_RBUTTONDBLCLK)) return 2;
    if (msg == UINT(up ? WM_MBUTTONUP : WM_MBUTTONDOWN) || (!up && msg == WM_MBUTTONDBLCLK)) return 4;
    return 0;
}

// Whether this message releases something the game still holds: it must get it even while the menu is open.
bool ReleasesHeld(UINT msg, WPARAM wp, LPARAM lp) {
    if (KeyMessage(msg)) return s_held_msg.ReleasesKey(MsgKey(wp, lp), msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN);
    if (msg != WM_INPUT) return s_held_msg.ReleasesButton(MsgButton(msg, true));
    if (s_held_raw.keys.none() && !s_held_raw.buttons) return false;
    RAWINPUT ri{};
    UINT size = sizeof(ri);
    const UINT got = GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT, &ri, &size, sizeof(RAWINPUTHEADER));
    if (got == UINT(-1) || got < sizeof(RAWINPUTHEADER)) return false;
    if (ri.header.dwType == RIM_TYPEKEYBOARD)
        return s_held_raw.ReleasesKey(RawKey(ri.data.keyboard), !(ri.data.keyboard.Flags & RI_KEY_BREAK));
    return ri.header.dwType == RIM_TYPEMOUSE &&
           s_held_raw.ReleasesButton(pairfocus::RawButtons(ri.data.mouse.usButtonFlags, true));
}

void ReleaseAlt(HWND w) {
    if (s_release || !g_old_proc) return;
    for (int i = 0; i < 2; ++i) {
        if (!s_alt.Take(i != 0)) continue;
        RAWINPUT up{};
        up.header.dwType = RIM_TYPEKEYBOARD;
        up.header.dwSize = sizeof(RAWINPUTHEADER) + sizeof(RAWKEYBOARD);
        up.header.hDevice = s_alt_device[i];
        up.header.wParam = RIM_INPUT;
        up.data.keyboard.MakeCode = 0x38;
        up.data.keyboard.VKey = VK_MENU;
        up.data.keyboard.Flags = static_cast<USHORT>(RI_KEY_BREAK | (i ? RI_KEY_E0 : 0));
        up.data.keyboard.Message = WM_SYSKEYUP;
        s_release = &up;
        const auto packet = reinterpret_cast<LPARAM>(&up);
        if (g_proc_unicode) CallWindowProcW(g_old_proc, w, WM_INPUT, RIM_INPUT, packet);
        else CallWindowProcA(g_old_proc, w, WM_INPUT, RIM_INPUT, packet);
        s_release = nullptr;
        LOG("[input] released held Alt in game on focus loss");
    }
}

// Set on the window thread before Windows necessarily reports the new foreground HWND.
std::atomic<bool> g_mouse_away{false};
thread_local int s_cursor_shows = 0;

using ClipCursorFn = BOOL(WINAPI*)(const RECT*);
ClipCursorFn g_clip_cursor_fn = nullptr;

void ReleasePointer(HWND w) {
    if (g_mouse_away.exchange(true)) return;
    if (GetCapture() == w) ReleaseCapture();
    // Unclip once. Repeated background calls could otherwise clear the next app's clip.
    if (g_clip_cursor_fn) g_clip_cursor_fn(nullptr);
    else ClipCursor(nullptr);
}

void RestorePointer() {
    g_mouse_away = false;
    while (s_cursor_shows > 0) {
        ShowCursor(FALSE);
        --s_cursor_shows;
    }
}

bool BeginPairSwitch(HWND w) {
    if (g_background_since.load()) return true;
    if (!FreshGameplay()) return false;
    g_background_since.store(GetTickCount64());
    ReleasePointer(w);
    ReleaseAlt(w);
    LOG("[local-test] background switch from unpaused gameplay");
    return true;
}

bool PeerWindow(HWND target) {
    DWORD pid = 0;
    return target && *PairProperty() && IsWindowVisible(target) && !IsIconic(target) &&
           GetWindowThreadProcessId(target, &pid) && pid != GetCurrentProcessId() &&
           GetPropW(target, PairProperty());
}

using SetCursorPosFn = BOOL(WINAPI*)(int, int);
SetCursorPosFn g_set_cursor_pos_fn = nullptr;

bool FilterPairLoss(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    using namespace pairfocus;
    const auto now = GetTickCount64();
    const auto since = g_background_since.load();
    const bool pending = Recent(now, g_switch_at) && PeerWindow(g_switch_target);
    const auto front = GetForegroundWindow();
    // WM_NCACTIVATE's lParam is not a destination HWND.
    const HWND to = msg == WM_KILLFOCUS ? reinterpret_cast<HWND>(wp) :
                    msg == WM_ACTIVATE ? reinterpret_cast<HWND>(lp) : nullptr;
    Destination dest = Destination::unknown;
    if (to) dest = PeerWindow(to) ? Destination::peer : Destination::other;
    else if (front && front != w) dest = PeerWindow(front) ? Destination::peer : Destination::other;
    else if (pending) dest = Destination::peer;
    const bool visible = IsWindowVisible(w) && !IsIconic(w) && !(msg == WM_ACTIVATE && HIWORD(wp));
    const bool coop = KeepCoop(session::PartnerConnected(), IsWindowVisible(w), FreshGameplay(), since != 0);
    const bool paired = w == g_test_window.load() &&
                        KeepPlaying(visible, FreshGameplay(), Recent(now, since) || pending, dest);
    const bool skip = (coop || paired) && BeginPairSwitch(w);
    LOG("[local-test] focus loss %s, destination %s, %s",
        msg == WM_KILLFOCUS ? "WM_KILLFOCUS" : msg == WM_ACTIVATE ? "WM_ACTIVATE" : "WM_NCACTIVATE",
        dest == Destination::peer ? "paired" : dest == Destination::other ? "other" : "unknown",
        skip ? "Windows only" : "passed to game");
    return skip;
}

LRESULT CALLBACK WndProcDetour(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    if (w == g_game_window.load()) {
        if (msg == WM_SETFOCUS || (msg == WM_ACTIVATE && LOWORD(wp) != WA_INACTIVE) ||
            (msg == WM_ACTIVATEAPP && wp) || msg == WM_NCDESTROY) {
            RestorePointer();
        } else if (msg == WM_SETCURSOR && LOWORD(lp) == HTCLIENT && GetForegroundWindow() != w) {
            // Hovering an inactive DS2 client must not hide the desktop cursor.
            SetCursor(LoadCursorW(nullptr, IDC_ARROW));
            if (!s_cursor_shows) {
                int count = ShowCursor(TRUE);
                if (count > 0) ShowCursor(FALSE);
                else {
                    ++s_cursor_shows;
                    while (count < 0 && s_cursor_shows < 16) {
                        count = ShowCursor(TRUE);
                        ++s_cursor_shows;
                    }
                }
            }
            return TRUE;
        }
        if (msg && msg == g_end_pair.load()) {
            // The peer left the foreground. Deliver deferred deactivation on the
            // owning thread only if this same handoff is still in effect.
            auto since = static_cast<ULONGLONG>(wp);
            const auto front = GetForegroundWindow();
            if (!since || front == w || (session::PartnerConnected() || (PeerWindow(front) && !IsIconic(w))) ||
                !g_background_since.compare_exchange_strong(since, 0)) return 0;
            LOG("[local-test] pair no longer active, resuming normal focus handling");
            msg = WM_ACTIVATE;
            wp = WA_INACTIVE;
            lp = 0;
            g_playing_at.store(0);
            g_switch_at = 0;
        } else if ((msg == WM_ACTIVATE && LOWORD(wp) == WA_INACTIVE) ||
                   (msg == WM_NCACTIVATE && !wp) || msg == WM_KILLFOCUS) {
            // DS2 checks all three states. DefWindowProc keeps Windows focus,
            // input routing and non-client painting intact.
            ReleasePointer(w);
            if (FilterPairLoss(w, msg, wp, lp))
                return g_proc_unicode ? DefWindowProcW(w, msg, wp, lp) : DefWindowProcA(w, msg, wp, lp);
        } else if (msg == WM_ACTIVATEAPP && !wp) {
            ReleasePointer(w);
        } else if (msg == WM_INPUT &&
                   (GET_RAWINPUT_CODE_WPARAM(wp) == RIM_INPUTSINK || GetForegroundWindow() != w)) {
            return g_proc_unicode ? DefWindowProcW(w, msg, wp, lp) : DefWindowProcA(w, msg, wp, lp);
        }
    }
    if (w == g_game_window.load() && ingame::Visible() && ReleasesHeld(msg, wp, lp)) {
        static thread_local int s_lines = 0;
        if (s_lines++ < 40) LOG("[input] the menu is open: the release of something the game held is passed on (message 0x%X, %u)", msg,
                                msg == WM_INPUT ? 0u : static_cast<unsigned>(wp & 0xFF));
        // The menu hears of it too, but a raw packet is read once: its handler would end it before the game reads it.
        LRESULT r = 0;
        if (msg != WM_INPUT) ingame::OnMessage(w, msg, wp, lp, &r);
    } else if (LRESULT r = 0; ingame::OnMessage(w, msg, wp, lp, &r)) {
        return r;
    }
    if (KeyMessage(msg)) s_held_msg.Key(MsgKey(wp, lp), msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN);
    else s_held_msg.Buttons(MsgButton(msg, false), MsgButton(msg, true));
    g_wndproc_thread.store(GetCurrentThreadId(), std::memory_order_relaxed);
    if (w == g_test_window.load() && wp == VK_F5 && (msg == WM_KEYDOWN || msg == WM_KEYUP)) {
        // Switch on release so the destination does not inherit a held shortcut.
        if (msg == WM_KEYUP && GetForegroundWindow() == w) {
            HWND target = nullptr;
            EnumWindows(FindPair, reinterpret_cast<LPARAM>(&target));
            if (!target || !FreshGameplay())
                LOG("[local-test] F5 skipped, need a visible partner and unpaused gameplay");
            else {
                g_switch_target = target;
                g_switch_at = GetTickCount64();
                LOG("[local-test] F5 transferring to paired game");
                if (!SetForegroundWindow(target)) {
                    g_switch_at = 0;
                    LOG("[local-test] Windows declined F5 focus transfer");
                }
            }
        }
        return 0;
    }
    switch (msg) {
        case WM_INPUT: g_in_input.fetch_add(1, std::memory_order_relaxed); break;
        case WM_KEYDOWN: case WM_KEYUP: case WM_SYSKEYDOWN: case WM_SYSKEYUP:
            g_in_key.fetch_add(1, std::memory_order_relaxed);
            break;
        case WM_CHAR: case WM_SYSCHAR: g_in_char.fetch_add(1, std::memory_order_relaxed); break;
        case WM_MOUSEMOVE: g_in_move.fetch_add(1, std::memory_order_relaxed); break;
        case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_MBUTTONDOWN:
        case WM_MBUTTONUP: case WM_MOUSEWHEEL:
            g_in_button.fetch_add(1, std::memory_order_relaxed);
            break;
        case WM_ACTIVATEAPP:
            LOG("[input] the game window %s (WM_ACTIVATEAPP, thread %lu)", wp ? "is active" : "lost focus",
                GetCurrentThreadId());
            // Keep the OS and overlay focus changes, but do not queue DS2's auto-menu.
            if (!wp && w == g_game_window.load() &&
                pairfocus::KeepCoop(session::PartnerConnected(), IsWindowVisible(w),
                                    FreshGameplay(), g_background_since.load() != 0) && BeginPairSwitch(w)) {
                LOG("[local-test] live focus loss, auto-menu suppressed");
                return 0;
            }
            if (!wp && w == g_test_window.load() && SwitchingCopies(w, lp)) {
                if (BeginPairSwitch(w)) {
                    LOG("[local-test] switched directly to paired game");
                    return 0;
                }
                LOG("[local-test] skipped paired sample, already paused, loading or no recent gameplay");
            }
            // Native deactivation clears its own controls. Never replay stale state next time.
            if (!wp) s_alt = {}, s_held_raw = {}, s_held_msg = {};
            g_switch_at = 0;
            g_background_since.store(0);
            g_playing_at.store(0);
            break;
        case WM_NCDESTROY:
            if (w == g_game_window.load()) {
                g_game_window.store(nullptr);
                g_playing_at.store(0);
                g_background_since.store(0);
                if (w == g_test_window.exchange(nullptr)) RemovePropW(w, PairProperty());
            }
            break;
        case WM_SIZE:
            LOG("[input] the game window resized: %ux%u (WM_SIZE type %llu)", LOWORD(lp), HIWORD(lp),
                static_cast<unsigned long long>(wp));
            break;
        case WM_DISPLAYCHANGE:
            LOG("[input] display mode changed: %ux%u, %llu bpp", LOWORD(lp), HIWORD(lp), static_cast<unsigned long long>(wp));
            break;
        default: g_in_other.fetch_add(1, std::memory_order_relaxed); break;
    }
    const auto prior = s_game_packet;
    s_game_packet = msg == WM_INPUT ? reinterpret_cast<HRAWINPUT>(lp) : nullptr;
    const auto result = g_proc_unicode ? CallWindowProcW(g_old_proc, w, msg, wp, lp)
                                       : CallWindowProcA(g_old_proc, w, msg, wp, lp);
    s_game_packet = prior;
    return result;
}

using GetRawInputDataFn = UINT(WINAPI*)(HRAWINPUT, UINT, LPVOID, PUINT, UINT);
using GetRawInputBufferFn = UINT(WINAPI*)(PRAWINPUT, PUINT, UINT);
GetRawInputDataFn g_raw_data_fn = nullptr;
GetRawInputBufferFn g_raw_buffer_fn = nullptr;

UINT WINAPI RawDataDetour(HRAWINPUT h, UINT cmd, LPVOID data, PUINT size, UINT header) {
    g_raw_data.fetch_add(1, std::memory_order_relaxed);
    g_raw_data_thread.store(GetCurrentThreadId(), std::memory_order_relaxed);
    // The game queries the size first, then reads the same packet synchronously.
    if (s_release && reinterpret_cast<const void*>(h) == s_release) {
        if (!size || header != sizeof(RAWINPUTHEADER) || (cmd != RID_HEADER && cmd != RID_INPUT))
            return UINT(-1);
        const UINT bytes = cmd == RID_HEADER ? header : s_release->header.dwSize;
        if (!data) { *size = bytes; return 0; }
        if (*size < bytes) { *size = bytes; return UINT(-1); }
        std::memcpy(data, s_release, bytes);
        return bytes;
    }
    const UINT bytes = g_raw_data_fn(h, cmd, data, size, header);
    if (!data || !h || h != s_game_packet || cmd != RID_INPUT || bytes == UINT(-1) ||
        bytes < sizeof(RAWINPUTHEADER)) return bytes;
    auto& raw = *static_cast<RAWINPUT*>(data);
    if (raw.header.dwType == RIM_TYPEKEYBOARD && bytes >= sizeof(RAWINPUTHEADER) + sizeof(RAWKEYBOARD)) {
        const auto& key = raw.data.keyboard;
        s_held_raw.Key(RawKey(key), !(key.Flags & RI_KEY_BREAK));
        if (key.VKey == VK_MENU || key.VKey == VK_LMENU || key.VKey == VK_RMENU) {
            const bool right = (key.Flags & RI_KEY_E0) != 0 || key.VKey == VK_RMENU;
            s_alt.Observe(right, !(key.Flags & RI_KEY_BREAK));
            s_alt_device[right] = raw.header.hDevice;
        }
    } else if (raw.header.dwType == RIM_TYPEMOUSE && bytes >= sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE)) {
        const unsigned flags = raw.data.mouse.usButtonFlags;
        s_held_raw.Buttons(pairfocus::RawButtons(flags, false), pairfocus::RawButtons(flags, true));
    }
    return bytes;
}
// Gameplay can continue in the background, but only the foreground window owns the mouse.

bool GameInFront() {
    const HWND w = g_game_window.load();
    return pairfocus::MayGrab(w != nullptr, g_mouse_away.load(), w == GetForegroundWindow());
}
using SetCaptureFn = HWND(WINAPI*)(HWND);
using SetCursorFn = HCURSOR(WINAPI*)(HCURSOR);
SetCaptureFn g_set_capture_fn = nullptr;
SetCursorFn g_set_cursor_fn = nullptr;

HWND WINAPI SetCaptureDetour(HWND target) {
    if (target && target == g_game_window.load() && !GameInFront()) return GetCapture();
    return g_set_capture_fn(target);
}
HCURSOR WINAPI SetCursorDetour(HCURSOR cursor) {
    if (!cursor && !GameInFront()) return GetCursor();
    return g_set_cursor_fn(cursor);
}
BOOL WINAPI ClipCursorDetour(const RECT* r) {
    return GameInFront() ? g_clip_cursor_fn(r) : TRUE;
}
BOOL WINAPI SetCursorPosDetour(int x, int y) { return GameInFront() ? g_set_cursor_pos_fn(x, y) : TRUE; }

UINT WINAPI RawBufferDetour(PRAWINPUT data, PUINT size, UINT header) {
    g_raw_buffer.fetch_add(1, std::memory_order_relaxed);
    g_raw_buffer_thread.store(GetCurrentThreadId(), std::memory_order_relaxed);
    return g_raw_buffer_fn(data, size, header);
}

// ---- [ui]: every toast goes through one function (the script's ShowToastMessage and ShowToastMessageResource) ----

// (toast list, String* text, int, u8, resource*, id*): int, -1 if not shown. The String's characters are its
// pointer; their length is at -8 (the Decima string header).
using ToastAddFn = std::int64_t(__fastcall*)(void*, void*, std::int32_t, std::uint8_t, void*, void*);
ToastAddFn g_toast_add = nullptr;
std::atomic<int> g_toasts_logged{0};

std::int64_t __fastcall ToastAddDetour(void* list, void* text, std::int32_t a3, std::uint8_t a4, void* a5, void* a6) {
    void* caller = _ReturnAddress();
    const std::int64_t r = g_toast_add(list, text, a3, a4, a5, a6);
    if (g_toasts_logged.fetch_add(1) < 100) {
        char s[160] = "";
        const char* chars = nullptr;
        std::int32_t len = 0;
        if (text && game::ReadMemory(text, &chars, 8) && chars && game::ReadMemory(chars - 8, &len, 4) && len > 0) {
            const std::size_t n = static_cast<std::size_t>(len) < sizeof(s) - 1 ? static_cast<std::size_t>(len) : sizeof(s) - 1;
            if (!game::ReadMemory(chars, s, n)) s[0] = 0;
            s[n] = 0;
        }
        LOG("[ui] toast: \"%s\" (length %d), args %d %u %p %p, list %p, from %s on thread %lu: returned %lld", s, len,
            a3, a4, a5, a6, list, Where(caller).c_str(), GetCurrentThreadId(), static_cast<long long>(r));
    }
    return r;
}

// ---- The log thread ----

void LogModules() {
    static const wchar_t* const kNames[] = {
        L"sl.interposer.dll", L"sl.dlss_g.dll", L"nvngx_dlssg.dll", L"sl.reflex.dll", L"sl.pcl.dll",
        L"amd_fidelityfx_loader_dx12.dll", L"amd_fidelityfx_framegeneration_dx12.dll", L"libxess.dll", L"libxess_fg.dll",
        L"libxell.dll", L"GameOverlayRenderer64.dll", L"RTSSHooks64.dll", L"RTSSHooks.dll", L"ReShade64.dll",
        L"OptiScaler.dll", L"d3d12.dll", L"D3D12Core.dll", L"dxgi.dll", L"d3d11.dll", L"nvapi64.dll", L"amdxc64.dll"};
    std::string loaded;
    for (const wchar_t* n : kNames) {
        HMODULE m = GetModuleHandleW(n);
        if (!m) continue;
        wchar_t path[MAX_PATH];
        const DWORD len = GetModuleFileNameW(m, path, MAX_PATH);
        char narrow[MAX_PATH * 2];
        const int k = WideCharToMultiByte(CP_UTF8, 0, path, static_cast<int>(len), narrow, sizeof(narrow) - 1, nullptr, nullptr);
        narrow[k > 0 ? k : 0] = 0;
        loaded += std::string("\n[gfx]   ") + narrow;
    }
    LOG("[gfx] modules loaded at the first present (frame generation, overlays, wrappers):%s", loaded.c_str());
}

void SubclassWindow(HWND w) {
    if (!w || !IsWindow(w)) return;
    g_proc_unicode = IsWindowUnicode(w) != 0;
    DWORD pid = 0;
    const DWORD owner = GetWindowThreadProcessId(w, &pid);
    WNDPROC old = g_proc_unicode
                      ? reinterpret_cast<WNDPROC>(GetWindowLongPtrW(w, GWLP_WNDPROC))
                      : reinterpret_cast<WNDPROC>(GetWindowLongPtrA(w, GWLP_WNDPROC));
    g_old_proc = old;
    const LONG_PTR prev = g_proc_unicode
                              ? SetWindowLongPtrW(w, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&WndProcDetour))
                              : SetWindowLongPtrA(w, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&WndProcDetour));
    if (prev) {
        g_end_pair = RegisterWindowMessageW(L"WilderTogether.EndLocalSwitch");
        if (g_end_pair.load()) g_game_window.store(w);
    }
    if (prev && *PairProperty()) {
        const bool tagged = g_end_pair.load() && SetPropW(w, PairProperty(), reinterpret_cast<HANDLE>(1)) != FALSE;
        if (tagged) g_test_window.store(w);
        LOG("[local-test] background experiment %s", tagged ? "ready" : "window tag failed");
    }
    char title[128] = "";
    GetWindowTextA(w, title, sizeof(title));
    LOG("[input] the game window %p (\"%s\", %s, made by thread %lu): its window procedure %s is watched (call-through)%s",
        static_cast<void*>(w), title, g_proc_unicode ? "unicode" : "ansi", owner, Where(reinterpret_cast<void*>(old)).c_str(),
        prev ? "" : ": FAILED");
}

DWORD WINAPI LogThread(LPVOID) {
    std::uint64_t seen_desc = 0, last_p = 0, last_p1 = 0, last_in[6] = {}, last_raw[2] = {};
    HWND watched = nullptr;
    bool modules_logged = false;
    int quiet = 0;
    for (unsigned tick = 1;; ++tick) {
        Sleep(1000);
        Description d;
        AcquireSRWLockShared(&g_desc_lock);
        d = g_desc;
        ReleaseSRWLockShared(&g_desc_lock);
        if (d.valid && d.serial != seen_desc) {
            seen_desc = d.serial;
            if (!g_log) {
                if (d.window && d.window != watched) SubclassWindow(d.window), watched = d.window;
                continue;
            }
            if (!modules_logged) LogModules(), modules_logged = true;
            const char* space = d.output_space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ? "HDR10 (PQ)"
                                : d.output_space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 ? "scRGB"
                                                                                           : "SDR";
            LOG("[gfx] swapchain %p (class vtable %s): window %p, %ux%u, %u buffers, %s (%d), swap effect %u, flags 0x%X, "
                "%s; output %s%s, max %.0f nits",
                d.chain, Where(d.vtable).c_str(), static_cast<void*>(d.window), d.width, d.height, d.buffers,
                FormatName(d.format), static_cast<int>(d.format), d.swap_effect, d.flags,
                d.fullscreen ? "EXCLUSIVE fullscreen" : "windowed or borderless", d.have_output ? space : "unknown",
                d.have_output ? "" : " (no IDXGIOutput6)", d.max_nits);
            if (d.window && d.window != watched) SubclassWindow(d.window), watched = d.window;
        }
        if (tick == 90 && g_presents.load() + g_presents1.load() == 0)
            LOG("[gfx] no DXGI present seen in 90 s: the game's swapchain does not use dxgi.dll's present (a frame "
                "generation swapchain?)");
        if (tick % 10 || !g_log) continue;
        const std::uint64_t p = g_presents.load(), p1 = g_presents1.load();
        if (p == last_p && p1 == last_p1) {
            if (++quiet > 1) continue;  // paused, minimised or loading: said once
        } else {
            quiet = 0;
        }
        const std::uint32_t sf = g_sync_flags.load();
        LOG("[gfx] 10 s: Present %llu, Present1 %llu (sync interval %u, flags 0x%X), from %s on thread %lu (caller "
            "changed %llu times in all), ResizeBuffers %llu in all",
            static_cast<unsigned long long>(p - last_p), static_cast<unsigned long long>(p1 - last_p1), sf >> 16,
            sf & 0xFFFF, Where(g_caller.load()).c_str(), g_present_thread.load(),
            static_cast<unsigned long long>(g_caller_changes.load()), static_cast<unsigned long long>(g_resizes.load()));
        last_p = p, last_p1 = p1;
        const std::uint64_t in[6] = {g_in_input.load(), g_in_key.load(), g_in_char.load(), g_in_move.load(),
                                     g_in_button.load(), g_in_other.load()};
        const std::uint64_t raw[2] = {g_raw_data.load(), g_raw_buffer.load()};
        if (watched || raw[0] || raw[1])
            LOG("[input] 10 s: window messages on thread %lu: WM_INPUT %llu, keys %llu, chars %llu, mouse moves %llu, "
                "buttons %llu, other %llu; GetRawInputData %llu (thread %lu), GetRawInputBuffer %llu (thread %lu)",
                g_wndproc_thread.load(), in[0] - last_in[0], in[1] - last_in[1], in[2] - last_in[2], in[3] - last_in[3],
                in[4] - last_in[4], in[5] - last_in[5], raw[0] - last_raw[0], g_raw_data_thread.load(),
                raw[1] - last_raw[1], g_raw_buffer_thread.load());
        std::memcpy(last_in, in, sizeof(in));
        std::memcpy(last_raw, raw, sizeof(raw));
    }
}

}  // namespace

void SampleBackground(unsigned long long now) {
    const auto w = g_game_window.load();
    if (!w) return;
    const auto input = game::ReadGameState();
    static bool wheel = false;
    static unsigned long long opened = 0, submitted = 0;
    const bool selecting = session::PartnerConnected() && input.known && (input.lo & (1ull << 8));
    if (selecting != wheel) {
        const auto calls = static_cast<unsigned long long>(g_presents.load()) + g_presents1.load();
        if (selecting) {
            submitted = calls;
            opened = now;
        } else {
            LOG("[wheel] view %llu present calls in %llu ms", calls - submitted, now - opened);
        }
        wheel = selecting;
    }
    const auto since = g_background_since.load();
    const HWND front = GetForegroundWindow();
    constexpr auto paused = (1ull << 30) | (1ull << 2);
    if (!since) {
        if (front != w) return;
        const auto& s = input;
        g_playing_at.store(s.known && !s.loading && !s.cutscene && !(s.lo & paused) ? now : 0);
        return;
    }
    if (now < since || now - since < 250) return;
    static ULONGLONG last = 0;
    if (last >= since && now - last < 1000) return;
    last = now;
    if (front == w) {
        auto expected = since;
        g_background_since.compare_exchange_strong(expected, 0);
        return;
    }
    if (!session::PartnerConnected() && (!PeerWindow(front) || IsIconic(w))) {
        if (front != w) PostMessageW(w, g_end_pair.load(), static_cast<WPARAM>(since), 0);
        return;
    }
    const auto state = game::ReadGameState();
    if (!state.known || state.loading || state.cutscene || since != g_background_since.load()) return;
    // UI visibility and the pause bit are separate. A live Esc menu is still a focus failure.
    if (state.lo & (1ull << 2)) {
        LOG("[local-test] background pause menu visible after %llu ms", now - since);
        return;
    }
    LOG("[local-test] gameplay background after %llu ms, paused %d", now - since, int((state.lo & (1ull << 30)) != 0));
}

struct {
    void *present = nullptr, *present1 = nullptr, *resize = nullptr, *resize1 = nullptr, *create = nullptr, *create_hwnd = nullptr;
    bool found = false;
} g_dxgi;

void WatchSwapchains() {
    auto& d = g_dxgi;
    d.found = FindSwapchainFunctions(&d.present, &d.present1, &d.resize, &d.resize1, &d.create, &d.create_hwnd);
    if (!d.found) return;
    if (d.create && hooks::Create("dxgi_create_swapchain", reinterpret_cast<CreateFn>(d.create), &CreateDetour, &g_create))
        hooks::EnableOne("dxgi_create_swapchain", d.create);
    if (d.create_hwnd && hooks::Create("dxgi_create_swapchain_hwnd", reinterpret_cast<CreateHwndFn>(d.create_hwnd), &CreateHwndDetour, &g_create_hwnd))
        hooks::EnableOne("dxgi_create_swapchain_hwnd", d.create_hwnd);
}

void Install(bool log) {
    g_log = log;
    if (const auto& [present, present1, resize, resize1, create, create_hwnd, found] = g_dxgi; found) {
        LOG("[gfx] DXGI swapchain functions: Present %s, Present1 %s, ResizeBuffers %s, ResizeBuffers1 %s, "
            "CreateSwapChain %s, CreateSwapChainForHwnd %s", Where(present).c_str(), Where(present1).c_str(),
            Where(resize).c_str(), Where(resize1).c_str(), Where(create).c_str(), Where(create_hwnd).c_str());
        hooks::Create("dxgi_present", reinterpret_cast<PresentFn>(present), &PresentDetour, &g_present);
        if (present1) hooks::Create("dxgi_present1", reinterpret_cast<Present1Fn>(present1), &Present1Detour, &g_present1);
        hooks::Create("dxgi_resize_buffers", reinterpret_cast<ResizeFn>(resize), &ResizeDetour, &g_resize);
        if (resize1) hooks::Create("dxgi_resize_buffers1", reinterpret_cast<Resize1Fn>(resize1), &Resize1Detour, &g_resize1);
    }
    if (HMODULE user32 = GetModuleHandleW(L"user32.dll")) {
        if (auto* f = reinterpret_cast<GetRawInputDataFn>(GetProcAddress(user32, "GetRawInputData")))
            hooks::Create("raw_input_data", f, &RawDataDetour, &g_raw_data_fn);
        if (auto* f = reinterpret_cast<GetRawInputBufferFn>(GetProcAddress(user32, "GetRawInputBuffer")))
            hooks::Create("raw_input_buffer", f, &RawBufferDetour, &g_raw_buffer_fn);
        if (auto* f = reinterpret_cast<SetCaptureFn>(GetProcAddress(user32, "SetCapture")))
            hooks::Create("set_capture", f, &SetCaptureDetour, &g_set_capture_fn);
        if (auto* f = reinterpret_cast<SetCursorFn>(GetProcAddress(user32, "SetCursor")))
            hooks::Create("set_cursor", f, &SetCursorDetour, &g_set_cursor_fn);
        if (auto* f = reinterpret_cast<ClipCursorFn>(GetProcAddress(user32, "ClipCursor")))
            hooks::Create("clip_cursor", f, &ClipCursorDetour, &g_clip_cursor_fn);
        if (auto* f = reinterpret_cast<SetCursorPosFn>(GetProcAddress(user32, "SetCursorPos")))
            hooks::Create("set_cursor_pos", f, &SetCursorPosDetour, &g_set_cursor_pos_fn);
    }
    if (!log) {
    } else if (void* t = game::Get().toast_add)
        hooks::Create("toast_add", reinterpret_cast<ToastAddFn>(t), &ToastAddDetour, &g_toast_add);
    else
        LOG("[ui] the toast function was not found: toasts not logged");
    if (HANDLE t = CreateThread(nullptr, 0, LogThread, nullptr, 0, nullptr)) CloseHandle(t);
}

}  // namespace ds2coop::gfxlog
