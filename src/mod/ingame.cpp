#include "mod/abilities.hpp"
#include "mod/binds.hpp"
#include "mod/teleport.hpp"
#include "mod/powers.hpp"
#include "mod/perks.hpp"
#include "mod/powerfx.hpp"
#include "mod/castindex.hpp"
#include "mod/castload.hpp"
#include "mod/bodies_logic.hpp"
#include "mod/config.hpp"
#include "mod/edition.hpp"
#include "mod/enemies.hpp"
#include "mod/bodyparts.hpp"
#include "mod/suits.hpp"
#include "mod/footprints.hpp"
#include "mod/ingame.hpp"
#include "mod/inspector.hpp"

#include <windows.h>
#include <windowsx.h>
#include <d3d12.h>
#include <dxgi1_6.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <array>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

#include "imgui.h"
#include "imgui_impl_dx12.h"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/music.hpp"
#include "mod/cargo-presets.hpp"
#include "mod/likes.hpp"
#include "mod/nametag.hpp"
#include "mod/truckseats.hpp"
#include "mod/skinprobe.hpp"
#include "mod/session.hpp"
#include "mod/party-jukebox.hpp"
#include <random>
#include "mod/party.hpp"
#include "mod/rescue.hpp"
#include "mod/selfcheck.hpp"
#include "mod/passenger.hpp"
#include "mod/vehicleprobe.hpp"
#include "mod/puppet.hpp"
#include "mod/visit.hpp"
#include "mod/overlay.hpp"
#include "mod/petcat.hpp"

namespace ds2coop::ingame {
namespace {

std::atomic<bool> g_on{false};
std::atomic<bool> g_failed{false};   // a GPU or drawing fault: never drawn again this run (the window takes over)
std::atomic<bool> g_ready{false};    // a game swapchain with a known D3D12 queue has presented
std::atomic<bool> g_visible{false};
std::atomic<bool> g_opened{false};   // set by Toggle when it opens: the present thread starts a fresh menu

// The queue each swapchain was made with (a reference held: queues live as long as the game's device).
SRWLOCK g_chains_lock = SRWLOCK_INIT;
std::unordered_map<void*, ID3D12CommandQueue*> g_chains;

ID3D12CommandQueue* QueueOf(void* chain) {
    AcquireSRWLockShared(&g_chains_lock);
    const auto it = g_chains.find(chain);
    ID3D12CommandQueue* q = it == g_chains.end() ? nullptr : it->second;
    ReleaseSRWLockShared(&g_chains_lock);
    return q;
}

// ---- the queue that presents: ExecuteCommandLists, hooked once the game's swapchain is seen ----
// 2026-12-11 (d4fadf0): the game's swapchain (made through Streamline) was neither seen being made nor answered
// GetDevice(ID3D12CommandQueue). The DIRECT queue that last submitted on the presenting thread is the one it presents
// with (the usual way DX12 overlays find it).
using EclFn = void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);
EclFn g_ecl = nullptr;
thread_local ID3D12CommandQueue* t_last_direct = nullptr;
std::atomic<bool> g_ecl_tried{false};

void STDMETHODCALLTYPE EclDetour(ID3D12CommandQueue* q, UINT n, ID3D12CommandList* const* lists) {
    if (q && q->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT) t_last_direct = q;
    g_ecl(q, n, lists);
}

// Once: the device from the swapchain's back buffer, a queue of our own made and released only to read the vtable.
void HookEcl(IDXGISwapChain* sc) {
    if (g_ecl_tried.exchange(true)) return;
    ID3D12Resource* buffer = nullptr;
    HRESULT hr = sc->GetBuffer(0, IID_PPV_ARGS(&buffer));
    ID3D12Device* dev = nullptr;
    if (SUCCEEDED(hr) && buffer) hr = buffer->GetDevice(IID_PPV_ARGS(&dev));
    if (buffer) buffer->Release();
    if (FAILED(hr) || !dev) {
        LOG("[ingame] no D3D12 device from the swapchain's back buffer (0x%08lX): no menu in the game",
            static_cast<unsigned long>(hr));
        return;
    }
    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ID3D12CommandQueue* q = nullptr;
    hr = dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&q));
    dev->Release();
    if (FAILED(hr) || !q) {
        LOG("[ingame] a probe queue could not be made (0x%08lX): no menu in the game", static_cast<unsigned long>(hr));
        return;
    }
    void* ecl = (*reinterpret_cast<void***>(q))[10];
    q->Release();
    if (hooks::Create("d3d12_execute_command_lists", reinterpret_cast<EclFn>(ecl), &EclDetour, &g_ecl))
        hooks::EnableOne("d3d12_execute_command_lists", ecl);
}

// What the swapchain answers (logged once per swapchain whose queue is unknown).
void Diagnose(IDXGISwapChain* sc) {
    auto ask = [&](REFIID iid) {
        IUnknown* u = nullptr;
        const HRESULT hr = sc->GetDevice(iid, reinterpret_cast<void**>(&u));
        if (u) u->Release();
        return static_cast<unsigned long>(hr);
    };
    ID3D12Resource* b = nullptr;
    const HRESULT hb = sc->GetBuffer(0, IID_PPV_ARGS(&b));
    if (b) b->Release();
    LOG("[ingame] swapchain %p answers: GetDevice ID3D12CommandQueue 0x%08lX, ID3D12Device 0x%08lX, IUnknown 0x%08lX; "
        "GetBuffer ID3D12Resource 0x%08lX", static_cast<void*>(sc), ask(__uuidof(ID3D12CommandQueue)),
        ask(__uuidof(ID3D12Device)), ask(__uuidof(IUnknown)), static_cast<unsigned long>(hb));
}

// ---- input: the game window's thread queues, the present thread feeds ImGui ----

struct Event {
    enum Kind : std::uint8_t { move, abs, button, wheel, key, chr, focus } kind;  // abs: a, b in 1/65535 of the window
    int a = 0, b = 0;
};
SRWLOCK g_input_lock = SRWLOCK_INIT;
std::vector<Event> g_input;  // under g_input_lock

void Push(Event e) {
    AcquireSRWLockExclusive(&g_input_lock);
    if (g_input.size() < 4096) g_input.push_back(e);
    ReleaseSRWLockExclusive(&g_input_lock);
}

ImGuiKey KeyOf(WPARAM vk) {
    switch (vk) {
        case VK_TAB: return ImGuiKey_Tab;
        case VK_LEFT: return ImGuiKey_LeftArrow;
        case VK_RIGHT: return ImGuiKey_RightArrow;
        case VK_UP: return ImGuiKey_UpArrow;
        case VK_DOWN: return ImGuiKey_DownArrow;
        case VK_HOME: return ImGuiKey_Home;
        case VK_END: return ImGuiKey_End;
        case VK_DELETE: return ImGuiKey_Delete;
        case VK_BACK: return ImGuiKey_Backspace;
        case VK_RETURN: return ImGuiKey_Enter;
        case VK_SPACE: return ImGuiKey_Space;
        case VK_CONTROL: return ImGuiMod_Ctrl;
        case VK_SHIFT: return ImGuiMod_Shift;
        case 'A': return ImGuiKey_A;
        case 'C': return ImGuiKey_C;
        case 'V': return ImGuiKey_V;
        case 'X': return ImGuiKey_X;
        case 'Z': return ImGuiKey_Z;
        default: return ImGuiKey_None;
    }
}

// ---- the GPU side (present thread, under g_gpu_lock) ----

constexpr UINT kFrames = 3;   // command allocators in turn (ImGui's NumFramesInFlight is the same)
constexpr UINT kRtvs = 16;    // back buffers at most
constexpr UINT kSrvs = 64;    // texture descriptors for ImGui (its font atlas)

SRWLOCK g_gpu_lock = SRWLOCK_INIT;
struct Gpu {
    bool up = false;
    ID3D12Device* dev = nullptr;
    ID3D12CommandQueue* queue = nullptr;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    ID3D12DescriptorHeap* rtv_heap = nullptr;
    UINT rtv_step = 0;
    ID3D12DescriptorHeap* srv_heap = nullptr;
    UINT srv_step = 0;
    bool srv_used[kSrvs] = {};
    ID3D12CommandAllocator* alloc[kFrames] = {};
    UINT64 alloc_done[kFrames] = {};  // the fence value that frees each allocator
    ID3D12GraphicsCommandList* list = nullptr;
    ID3D12Fence* fence = nullptr;
    UINT64 fence_value = 0;
    HANDLE event = nullptr;
    UINT frame = 0;
    float scale = 0;
} g;
ImGuiStyle g_base_style;
LARGE_INTEGER g_qpf{}, g_last{};

template <class T>
void Release(T*& p) {
    if (p) p->Release(), p = nullptr;
}

bool WaitFence(UINT64 v) {
    if (!g.fence || g.fence->GetCompletedValue() >= v) return true;
    if (FAILED(g.fence->SetEventOnCompletion(v, g.event))) return false;
    return WaitForSingleObject(g.event, 2000) == WAIT_OBJECT_0;
}

void SrvAlloc(ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE* cpu, D3D12_GPU_DESCRIPTOR_HANDLE* gpu) {
    for (UINT i = 0; i < kSrvs; ++i) {
        if (g.srv_used[i]) continue;
        g.srv_used[i] = true;
        cpu->ptr = g.srv_heap->GetCPUDescriptorHandleForHeapStart().ptr + SIZE_T(i) * g.srv_step;
        gpu->ptr = g.srv_heap->GetGPUDescriptorHandleForHeapStart().ptr + UINT64(i) * g.srv_step;
        return;
    }
    cpu->ptr = 0, gpu->ptr = 0;
}

void SrvFree(ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE cpu, D3D12_GPU_DESCRIPTOR_HANDLE) {
    const SIZE_T base = g.srv_heap->GetCPUDescriptorHandleForHeapStart().ptr;
    if (cpu.ptr >= base) {
        const SIZE_T i = (cpu.ptr - base) / g.srv_step;
        if (i < kSrvs) g.srv_used[i] = false;
    }
}

void Down() {
    if (g.fence) WaitFence(g.fence_value);
    if (g.up) {
        ImGui_ImplDX12_Shutdown();
        ImGui::DestroyContext();
    }
    for (auto*& a : g.alloc) Release(a);
    Release(g.list);
    Release(g.rtv_heap);
    Release(g.srv_heap);
    Release(g.fence);
    Release(g.dev);
    if (g.event) CloseHandle(g.event);
    Gpu fresh;
    g = fresh;  // the queue reference belongs to g_chains
}

void Fail(const char* what, HRESULT hr) {
    LOG("[ingame] %s failed (0x%08lX): the menu in the game is off for this run; %s opens the co-op window instead",
        what, static_cast<unsigned long>(hr), "the menu key");
    g_failed.store(true);
    g_visible.store(false);
    Down();
    overlay::ShowWindowInstead();
}

// The look: the game's own HUD (2026-12-12, from the owner's screenshot): near-black see-through panels, white text,
// the game's cyan (the cargo / vehicle holograms) for lines, marks and the hovered or pressed control. Square corners,
// thin cyan outlines instead of filled blue buttons.
void Style() {
    ImGui::StyleColorsDark();
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 0, s.FrameRounding = 0, s.GrabRounding = 0, s.PopupRounding = 0, s.ChildRounding = 0;
    s.WindowPadding = ImVec2(16, 14), s.FramePadding = ImVec2(10, 5), s.ItemSpacing = ImVec2(8, 8);
    s.WindowBorderSize = 1, s.FrameBorderSize = 1, s.WindowTitleAlign = ImVec2(0.0f, 0.5f);
    ImVec4* c = s.Colors;
    const ImVec4 cyan(0.27f, 0.92f, 0.96f, 1.00f);
    auto cy = [&](float a) { return ImVec4(cyan.x, cyan.y, cyan.z, a); };
    c[ImGuiCol_WindowBg] = ImVec4(0.02f, 0.04f, 0.05f, 0.82f);
    c[ImGuiCol_PopupBg] = ImVec4(0.02f, 0.04f, 0.05f, 0.95f);
    c[ImGuiCol_Border] = cy(0.55f);
    c[ImGuiCol_TitleBg] = c[ImGuiCol_TitleBgActive] = c[ImGuiCol_TitleBgCollapsed] = ImVec4(0.03f, 0.10f, 0.12f, 0.95f);
    c[ImGuiCol_FrameBg] = ImVec4(0.00f, 0.00f, 0.00f, 0.45f);
    c[ImGuiCol_FrameBgHovered] = cy(0.12f);
    c[ImGuiCol_FrameBgActive] = cy(0.22f);
    c[ImGuiCol_Button] = ImVec4(0.00f, 0.00f, 0.00f, 0.35f);
    c[ImGuiCol_ButtonHovered] = cy(0.22f);
    c[ImGuiCol_ButtonActive] = cy(0.45f);
    c[ImGuiCol_Header] = cy(0.18f);
    c[ImGuiCol_HeaderHovered] = cy(0.28f);
    c[ImGuiCol_HeaderActive] = cy(0.45f);
    c[ImGuiCol_CheckMark] = cyan;
    c[ImGuiCol_SliderGrab] = cyan;
    c[ImGuiCol_SliderGrabActive] = cyan;
    c[ImGuiCol_Separator] = cy(0.35f);
    c[ImGuiCol_SeparatorHovered] = cy(0.70f);
    c[ImGuiCol_SeparatorActive] = cyan;
    c[ImGuiCol_TextSelectedBg] = cy(0.35f);
    c[ImGuiCol_NavHighlight] = cyan;
    c[ImGuiCol_Text] = ImVec4(0.94f, 0.97f, 0.97f, 1.00f);
    c[ImGuiCol_TextDisabled] = ImVec4(0.52f, 0.64f, 0.66f, 1.00f);
    g_base_style = s;
}

bool Up(ID3D12CommandQueue* queue, DXGI_FORMAT format, UINT width, UINT height) {
    g.queue = queue;
    g.format = format;
    HRESULT hr = queue->GetDevice(IID_PPV_ARGS(&g.dev));
    if (FAILED(hr)) return Fail("getting the game's device", hr), false;
    D3D12_DESCRIPTOR_HEAP_DESC rd{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kRtvs, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    if (FAILED(hr = g.dev->CreateDescriptorHeap(&rd, IID_PPV_ARGS(&g.rtv_heap)))) return Fail("an RTV heap", hr), false;
    g.rtv_step = g.dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    D3D12_DESCRIPTOR_HEAP_DESC sd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kSrvs, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    if (FAILED(hr = g.dev->CreateDescriptorHeap(&sd, IID_PPV_ARGS(&g.srv_heap)))) return Fail("an SRV heap", hr), false;
    g.srv_step = g.dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    for (auto*& a : g.alloc)
        if (FAILED(hr = g.dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a))))
            return Fail("a command allocator", hr), false;
    if (FAILED(hr = g.dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g.alloc[0], nullptr, IID_PPV_ARGS(&g.list))))
        return Fail("a command list", hr), false;
    g.list->Close();
    if (FAILED(hr = g.dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g.fence)))) return Fail("a fence", hr), false;
    g.event = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;  // nothing written next to the game
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.MouseDrawCursor = true;  // the game hides the system cursor
    wchar_t win[MAX_PATH] = L"";
    GetWindowsDirectoryW(win, MAX_PATH);
    char font[MAX_PATH * 3] = "";
    WideCharToMultiByte(CP_UTF8, 0, (std::wstring(win) + L"\\Fonts\\segoeui.ttf").c_str(), -1, font, sizeof(font), nullptr, nullptr);
    const bool own_font = GetFileAttributesA(font) != INVALID_FILE_ATTRIBUTES && io.Fonts->AddFontFromFileTTF(font, 18.0f);
    if (!own_font) io.Fonts->AddFontDefault();
    Style();

    ImGui_ImplDX12_InitInfo info;
    info.Device = g.dev;
    info.CommandQueue = queue;
    info.NumFramesInFlight = static_cast<int>(kFrames);
    info.RTVFormat = format;
    info.DSVFormat = DXGI_FORMAT_UNKNOWN;
    info.SrvDescriptorHeap = g.srv_heap;
    info.SrvDescriptorAllocFn = &SrvAlloc;
    info.SrvDescriptorFreeFn = &SrvFree;
    if (!ImGui_ImplDX12_Init(&info)) {
        ImGui::DestroyContext();
        return Fail("the menu's renderer", E_FAIL), false;
    }
    g.up = true;
    QueryPerformanceFrequency(&g_qpf);
    QueryPerformanceCounter(&g_last);
    LOG("[ingame] the menu's renderer is up: queue %p, %ux%u, format %d, font %s", static_cast<void*>(queue), width,
        height, static_cast<int>(format), own_font ? "Segoe UI" : "ImGui's own");
    return true;
}

// ---- the menu (present thread) ----

struct Form {
    bool join = false, steam = false;
    char address[128] = "";
    char port[8] = "";
} g_form;

// The saved values the form was last filled from: reopening keeps what was typed but not yet used (2026-12-12, the
// owner: "text vanishes if i dont press connect"); it is refilled only when the saved values change.
struct Filled {
    bool done = false;
    CoopRole role{};
    bool join_saved = false, steam = false;
    std::string address;
    unsigned port = 0;
} g_filled;

void Fill(const overlay::View& v) {
    if (g_filled.done && g_filled.role == v.role && g_filled.join_saved == v.join_saved &&
        g_filled.address == v.host_address && g_filled.port == v.port && g_filled.steam == v.steam)
        return;
    g_filled = {true, v.role, v.join_saved, v.steam, v.host_address, static_cast<unsigned>(v.port)};
    g_form.join = v.role != CoopRole::off ? v.role == CoopRole::guest : v.join_saved;
    g_form.steam = v.steam;
    std::snprintf(g_form.address, sizeof(g_form.address), "%s", v.host_address.c_str());
    std::snprintf(g_form.port, sizeof(g_form.port), "%u", v.port);
}

// The co-op tab: status, players, connection, host settings and the player's own suit (the owner, 2026-12-13: one
// tab for the main connection and settings, another for debug and testing).
void MainTab(const overlay::View& v, float wrap) {
    ImGui::SeparatorText("Players");
    ImGui::TextUnformatted(v.players.c_str());
    ImGui::BeginDisabled(!v.connected);
    if (ImGui::Button(v.go_label.c_str())) overlay::Request(overlay::Action::go_to);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!v.many);
    if (ImGui::Button(">")) overlay::Request(overlay::Action::next_target);
    ImGui::EndDisabled();

    likes::Draw(wrap);

    ImGui::SeparatorText("Connection");
    if (ImGui::RadioButton("Host", !g_form.join)) g_form.join = false;
    ImGui::SameLine();
    if (ImGui::RadioButton("Join", g_form.join)) g_form.join = true;
    ImGui::BeginDisabled(!g_form.join);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
    ImGui::InputTextWithHint("Host's address", "empty: find it on this network; or a Steam code", g_form.address, sizeof(g_form.address));
    ImGui::EndDisabled();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 5);
    ImGui::InputText("Port", g_form.port, sizeof(g_form.port), ImGuiInputTextFlags_CharsDecimal);
    if (!g_form.join) ImGui::Checkbox("Friends can join over Steam", &g_form.steam);
    if (g_form.join) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
        const std::string now = visit::Status();
        ImGui::TextDisabled("%s", !now.empty() ? now.c_str()
                                               : "Load your own save, then connect: you play in a copy of the host's world. Your save is not touched, only likes come home. Disconnect: back to the title.");
        ImGui::PopTextWrapPos();
        if (visit::Here() && ImGui::Button("Load the host's world again")) visit::RequestAgain();
    }
    if (ImGui::Button(v.role == CoopRole::off ? "Connect" : "Reconnect"))
        overlay::Request(overlay::Action::connect, g_form.join, g_form.address, g_form.port, g_form.steam);
    ImGui::SameLine();
    ImGui::BeginDisabled(v.role == CoopRole::off);
    if (ImGui::Button("Disconnect")) overlay::Request(overlay::Action::disconnect);
    ImGui::EndDisabled();
    if (!v.steam_address.empty()) {
        if (ImGui::Button("Invite a Steam friend")) overlay::Request(overlay::Action::steam_invite);
        ImGui::SameLine();
        if (ImGui::Button("Copy the Steam code")) ImGui::SetClipboardText(v.steam_address.c_str());
    }
    if (!g_form.join && g_form.steam) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
        ImGui::TextDisabled("%s", !v.steam_problem.empty() ? v.steam_problem.c_str()
                                  : v.steam_address.empty() ? "Press Connect to host with Steam on."
                                  : "Friends accept the invitation, or paste the code as the host's address. Give it only to people you trust.");
        ImGui::PopTextWrapPos();
    }

    ImGui::SeparatorText("Host settings");
    const bool host = v.role == CoopRole::host || (v.role == CoopRole::off && !g_form.join);
    bool ff = v.friendly;
    ImGui::BeginDisabled(!host);
    if (ImGui::Checkbox("Friendly fire", &ff)) overlay::Request(overlay::Action::friendly, g_form.join, {}, {}, ff);
    ImGui::EndDisabled();
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
    ImGui::TextDisabled("%s", host ? "Saved at once. Shots between players are not shared yet: it takes effect when they are."
                                   : "Only the host can change this: the host's game decides hits.");
    ImGui::PopTextWrapPos();

    // The suit picker is hidden for now (the owner, 2026-12-14); its code stays. Set true to show it again.
    constexpr bool kShowSuit = false;
    if constexpr (kShowSuit) {
    ImGui::SeparatorText("Suit");
        const std::vector<suits::Suit> list = suits::Available();
        const int current = suits::Current();
        const char* shown = "-";
        for (const suits::Suit& s : list)
            if (s.type == current) shown = s.name;
        ImGui::BeginDisabled(list.empty());
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12);
        if (ImGui::BeginCombo("##suit", shown)) {
            for (const suits::Suit& s : list)
                if (ImGui::Selectable(s.name, s.type == current) && s.type != current) suits::Request(s.type);
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
        if (const std::string note = suits::LastNote(); !note.empty()) ImGui::TextDisabled("%s", note.c_str());
        if (list.empty()) ImGui::TextDisabled("Your suits show once you are in the world.");
        ImGui::PopTextWrapPos();
    }

}

// The next key pressed in the menu becomes the power key (the owner, 2026-12-26).
std::atomic<int> g_picked{0};
std::atomic<ULONGLONG> g_pick_until{0};  // the button renews it on each frame it waits

void PowerKey(const overlay::View& v) {
    static bool s_wait = false;
    static std::string s_note;
    const ULONGLONG now = GetTickCount64();
    const bool over = now >= g_pick_until;  // Esc, or the menu was closed or on another tab; read before the key, which is set first
    if (const int vk = g_picked.exchange(0); s_wait && vk) {
        s_wait = false;
        g_pick_until = 0;
        if (KeyName(vk).empty()) s_note = "That key cannot be used: pick a letter, a digit, F1 to F24, Home, End, Insert, PageUp or PageDown.";
        else if (vk == OverlayKeyCode(v.toggle) || vk == likes::Key() || vk == VK_F1) s_note = KeyName(vk) + " is already used by this mod.";
        else overlay::Request(overlay::Action::power_key, false, {}, {}, false, vk);
    }
    if (over) s_wait = false;
    const std::string key = KeyName(abilities::Key());
    ImGui::AlignTextToFramePadding();
    ImGui::Text("Power key: %s", key.empty() ? "off" : key.c_str());
    ImGui::SameLine();
    if (ImGui::Button(s_wait ? "Press a key (Esc: cancel)###power_key" : "Change###power_key")) s_wait = !s_wait, s_note.clear();
    g_pick_until = s_wait ? now + 500 : 0;
    ImGui::TextDisabled("%s", s_note.empty() ? "Pick one the game does not use: the game still gets the key too. F1 in the game lists all controls." : s_note.c_str());
}

// The Settings tab (the owner, 2026-12-23): the character you wear (remembered; its abilities will be listed here later),
// your suit's colour, what is new after an update, and the party display.
void PartyJukebox(bool together) {
    if (!ImGui::CollapsingHeader("Party jukebox")) return;
    ImGui::PushID("jukebox");
    const auto now=music::Playing();
    const auto songs=music::Songs();
    auto find=[&](int id) { return std::find_if(songs.begin(),songs.end(),[&](auto& s){return s.number==id;}); };
    auto title=[](const music::Song& s) {
        return s.title.empty() ? "Track "+std::to_string(s.number) : s.title+"  "+s.artist;
    };
    if (auto it=find(now.number);it!=songs.end()) {
        ImGui::TextWrapped("%s  %d:%02d / %d:%02d",title(*it).c_str(),now.seconds/60,now.seconds%60,it->seconds/60,it->seconds%60);
        if (it->seconds>0) ImGui::ProgressBar(std::clamp(float(now.seconds)/float(it->seconds),0.f,1.f));
    }
    if (now.state==music::State::silenced) ImGui::TextDisabled("Music suspended by the game");
    if (now.state==music::State::paused) ImGui::TextDisabled("Paused");
    if (now.state==music::State::none) ImGui::TextDisabled("Stopped");
    if (together && session::Active()) for (int i=0;i<net::ListenTogether::kPlayers;++i) {
        if (i==session::MyPlayer() || !session::PlayerConnected(i)) continue;
        net::Music peer;
        const auto name=session::DisplayName(i);
        if (!session::ReadMusic(i,&peer)) ImGui::TextDisabled("%s  waiting for music update",name.c_str());
        else if (peer.state==net::MusicState::none)
            ImGui::Text("%s  %s",name.c_str(),peer.seconds==net::kHearsOn?"ready":peer.seconds==net::kHearsNotNow?"restricted":"off / legacy");
        else {
            ImGui::TextWrapped("%s  %s  %s",name.c_str(),peer.title.c_str(),peer.state==net::MusicState::paused?"paused":"playing");
            if (peer.number==now.number && now.state==music::State::playing && peer.state==net::MusicState::playing)
                ImGui::TextDisabled("Reported position relative to yours  %+d s",int(peer.seconds)-now.seconds);
            else if (find(peer.number)==songs.end()) ImGui::TextDisabled("Unavailable locally");
        }
    }
    static jukebox::Queue q;
    static ImGuiTextFilter filter;
    filter.Draw("Find song or artist");
    if (ImGui::BeginListBox("Unlocked songs",ImVec2(-1,ImGui::GetTextLineHeightWithSpacing()*6))) {
        for (const auto& s:songs) {
            auto label=title(s);
            if (!filter.PassFilter(label.c_str())) continue;
            ImGui::PushID(s.number);
            if (ImGui::SmallButton("+") && q.ids.size()<64) q.Add(s.number);
            ImGui::SameLine();
            if (ImGui::Selectable(label.c_str(),s.number==now.number)) music::Request(music::Ask::play,s.number);
            ImGui::PopID();
        }
        ImGui::EndListBox();
    }
    ImGui::TextDisabled("Select to play or use + to queue. Play next changes the group song when linked.");
    if (ImGui::Button("Pause")) music::Request(music::Ask::pause);
    ImGui::SameLine();
    if (ImGui::Button("Resume")) music::Request(music::Ask::resume);
    ImGui::SameLine();
    if (ImGui::Button("Stop")) music::Request(music::Ask::stop);
    if (!q.ids.empty()) {
        if (ImGui::Button("Play next")) {
            int id=q.Next([&](int x){return find(x)!=songs.end();});
            if (id) music::Request(music::Ask::play,id);
        }
        ImGui::SameLine();
        if (ImGui::Button("Shuffle")) {
            static std::mt19937 rng(GetTickCount());
            std::shuffle(q.ids.begin(),q.ids.end(),rng);
        }
        ImGui::SameLine();
        if (ImGui::Button("Clear queue")) q.ids.clear();
        ImGui::TextDisabled("%zu / 64 queued",q.ids.size());
        for (size_t j=0;j<q.ids.size();++j) {
            ImGui::PushID(static_cast<int>(j));
            bool remove=ImGui::SmallButton("Remove");
            if (j) {
                ImGui::SameLine();
                if (ImGui::SmallButton("Up")) std::swap(q.ids[j],q.ids[j-1]);
            }
            auto it=find(q.ids[j]);
            ImGui::SameLine();
            ImGui::TextWrapped("%s",it==songs.end()?"Unavailable":title(*it).c_str());
            ImGui::PopID();
            if (remove) { q.ids.erase(q.ids.begin()+j); break; }
        }
    }
    ImGui::TextWrapped("%s",music::Note().c_str());
    ImGui::PopID();
}

void SettingsTab(const overlay::View& v, float wrap) {
    ImGui::SeparatorText("Character");
    {
        const std::vector<castload::Entry> cast = castload::List();
        const std::string chosen = castload::ChosenKey();
        const auto usable = [&](const castload::Look& l) {
            return l.key.empty() || std::any_of(cast.begin(), cast.end(), [&](const castload::Entry& c) { return c.key == l.key && (c.ready || c.can_load); });
        };
        const auto wear = [&](const castload::Look& l) {
            if (l.key == chosen) return;
            if (l.key.empty()) return castload::RequestTakeOff();
            for (const castload::Entry& c : cast)
                if (c.key == l.key) return castload::RequestWear(c.index);
        };
        const castload::Look* now = castload::LookOf(chosen);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
        if (ImGui::BeginCombo("Who", now ? now->who.data() : "Another character")) {
            std::string_view last;  // a character's looks stand together: its first usable one is its row
            for (const castload::Look& l : castload::kLooks) {
                if (l.who == last || !usable(l)) continue;
                last = l.who;
                const bool on = now && now->who == l.who;
                if (ImGui::Selectable(l.who.data(), on) && !on) wear(l);
            }
            ImGui::EndCombo();
        }
        if (now) {
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
            if (ImGui::BeginCombo("Look", now->look.data())) {
                for (const castload::Look& l : castload::kLooks)
                    if (l.who == now->who && usable(l) && ImGui::Selectable(l.look.data(), l.key == chosen)) wear(l);
                ImGui::EndCombo();
            }
        }
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
        if (const std::string note = castload::LastNote(); !note.empty()) ImGui::TextDisabled("%s", note.c_str());
        ImGui::TextDisabled("Remembered: worn again each time you play. The others see it too.");
        PowerKey(v);
        if (now) perks::Options(now->who);
        ImGui::PopTextWrapPos();
    }

    ImGui::SeparatorText("Suit colour");
    {
        static const std::vector<const char*> s_colours = [] {
            std::vector<const char*> list{"By player (host blue, guests purple and amber)"};
            list.insert(list.end(), std::begin(bodies::kSuitColourNames), std::end(bodies::kSuitColourNames));
            return list;
        }();
        int colour = v.suit_colour >= 0 && v.suit_colour < int(s_colours.size()) ? v.suit_colour : 0;
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 18);
        if (ImGui::Combo("##suit_colour", &colour, s_colours.data(), int(s_colours.size())))
            overlay::Request(overlay::Action::suit_colour, false, {}, {}, false, colour);
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
        ImGui::TextDisabled("Your suit's lights and your Odradek at rest, on your screen and the others'. Saved at once.");
        ImGui::PopTextWrapPos();
    }

    ImGui::SeparatorText("Music");
    bool listen = v.listen;
    PartyJukebox(listen);
    if (ImGui::Checkbox("Listen together", &listen)) overlay::Request(overlay::Action::listen, false, {}, {}, listen);
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
    ImGui::TextDisabled("The song another player starts plays for you too, and yours for them, if they have this on. Start a song yourself to choose the next one. The volume stays your own.");
    ImGui::PopTextWrapPos();

    presets::Panel();
    ImGui::SeparatorText("What is new");
    bool welcome = v.welcome;
    if (ImGui::Checkbox("Show what is new after an update", &welcome))
        overlay::Request(overlay::Action::welcome, g_form.join, {}, {}, welcome);

    ImGui::SeparatorText("Party");
    party::Options();
}

// Debug and testing: saved spots, cutscene characters, powers, god mode. Taken out (the owner, 2026-12-25): the MULE test, playing a
// scene, what the bodies show, the game's own character switch.
// Listen together, step 1 (docs/re/music-player.md): the game's music player driven from here, alone.
void MusicTest(float wrap) {
    ImGui::SeparatorText("Music (test)");
    static int s_at = 0;
    const auto songs = music::Songs();
    if (songs.empty()) return ImGui::TextDisabled("No songs found yet.");
    s_at = std::clamp(s_at, 0, static_cast<int>(songs.size()) - 1);
    const auto label = [](const music::Song& s) { return s.title.empty() ? "song " + std::to_string(s.number) : s.artist.empty() ? s.title : s.title + " - " + s.artist; };
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 20);
    if (ImGui::BeginCombo("Song", label(songs[s_at]).c_str())) {
        for (int i = 0; i < static_cast<int>(songs.size()); ++i) {
            ImGui::PushID(i);
            if (ImGui::Selectable(label(songs[i]).c_str(), i == s_at)) s_at = i;
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (ImGui::Button("Play")) music::Request(music::Ask::play, songs[s_at].number);
    ImGui::SameLine();
    if (ImGui::Button("Pause")) music::Request(music::Ask::pause);
    ImGui::SameLine();
    if (ImGui::Button("Resume")) music::Request(music::Ask::resume);
    ImGui::SameLine();
    if (ImGui::Button("Stop")) music::Request(music::Ask::stop);
    const music::Now now = music::Playing();
    for (const auto& s : songs) {
        if (s.number != now.number) continue;
        ImGui::SameLine();
        if (ImGui::Button("Go to the middle")) music::Request(music::Ask::seek, s.seconds / 2);
        static const char* const kStates[] = {"", "Playing", "Paused", "Silenced by the game"};
        ImGui::Text("%s: %s, %d:%02d of %d:%02d", kStates[static_cast<int>(now.state)], label(s).c_str(), now.seconds / 60, now.seconds % 60, s.seconds / 60, s.seconds % 60);
    }
    if (const std::string note = music::Note(); !note.empty()) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
        ImGui::TextDisabled("%s", note.c_str());
        ImGui::PopTextWrapPos();
    }
}

void DebugTab(const overlay::View& v, float wrap) {
    if (castload::Wearing()) {  // tools to fit a character: not in the players' edition (the owner, 2026-12-26)
        ImGui::SeparatorText("Character you wear");
        game::GearTuning t = game::GetGearTuning();
        bool changed = false, save = false;
        static constexpr struct { const char* name; castload::Piece bit; } kPieces[] = {
            {"Glasses", castload::kGlasses}, {"Hat", castload::kHat}, {"Gloves", castload::kGloves},
            {"Exoskeleton", castload::kExoskeleton}, {"Rain hood", castload::kHood}, {"Boots", castload::kBoots}};
        ImGui::TextUnformatted("Sam's gear on it, for the others too. Kept for each look");
        for (const auto& p : kPieces) {
            bool on = ((castload::kKept ^ t.switched) & p.bit) != 0;
            if (&p != kPieces) ImGui::SameLine();
            if (ImGui::Checkbox(p.name, &on)) t.switched ^= p.bit, changed = save = true;
        }
        for (int k = 0; k < 2; ++k) {
            ImGui::PushID(k);
            float up = t.head_up[k] * 100.f, back = t.head_back[k] * 100.f;
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
            if (ImGui::SliderFloat(k ? "Glasses up / down (cm)" : "Hat up / down (cm)", &up, -10.f, 10.f, "%.1f")) t.head_up[k] = up / 100.f, changed = true;
            save |= ImGui::IsItemDeactivatedAfterEdit();
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
            if (ImGui::SliderFloat(k ? "Glasses back / forward (cm)" : "Hat back / forward (cm)", &back, -10.f, 10.f, "%.1f")) t.head_back[k] = back / 100.f, changed = true;
            save |= ImGui::IsItemDeactivatedAfterEdit();
            ImGui::PopID();
        }
        if (const int count = castload::PieceCount(); count > 0) {
            int piece = castload::HiddenPiece();
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
            if (ImGui::SliderInt("Hide one piece (find the hair)", &piece, 0, count, piece ? "%d" : "none")) castload::RequestHidePiece(piece);
        }
        {
            int layer = castload::HiddenHoodLayer();
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
            if (ImGui::SliderInt("Hide one layer of the raised rain hood", &layer, 0, 4, layer ? "%d" : "none")) castload::RequestHideHoodLayer(layer);
        }
        {
            std::string name;
            int count = 0, at = abilities::fx::Tried(&name, &count);
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
            if (ImGui::SliderInt("Try an effect at your feet", &at, 0, std::max(count, 1), at ? "%d" : "none") && at) abilities::fx::Try(at);
            if (at) {
                ImGui::SameLine();
                if (ImGui::Button("Again")) abilities::fx::Try(at);
                ImGui::TextUnformatted(name.c_str());
            }
        }
        {
            bool on = skinprobe::WetTest() >= 0;
            float wet = std::max(skinprobe::WetTest(), 0.f);
            if (ImGui::Checkbox("Wetness (test)", &on)) skinprobe::SetWetTest(on ? 1.f : -1.f);
            if (on) {
                ImGui::SameLine();
                ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
                if (ImGui::SliderFloat("##wetness", &wet, 0.f, 1.f, "%.2f")) skinprobe::SetWetTest(wet);
            }
        }
        if (bool on = footprints::ColourTest(); ImGui::Checkbox("Footprint colours (test)", &on)) footprints::SetColourTest(on);
        if (bool on = petcat::Wanted(); ImGui::Checkbox("Floating cat beside you (test)", &on)) petcat::SetWanted(on);
        if (changed) game::SetGearTuning(t);
        if (save) castload::RequestSaveGear();
    }
    (void)v;
    ImGui::SeparatorText("Save kept in memory (test for visiting, play alone)");
    if (ImGui::Button("1 Copy this world")) visit::RequestTest(visit::Test::copy);
    ImGui::SameLine();
    if (ImGui::Button("2 Load the copy")) visit::RequestTest(visit::Test::load);
    ImGui::SameLine();
    if (ImGui::Button("3 Back to the title")) visit::RequestTest(visit::Test::title);
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
    if (const std::string note = visit::TestNote(); !note.empty()) ImGui::TextUnformatted(note.c_str());
    ImGui::TextDisabled("Your saves are backed up first, and no save file is written between 2 and the title screen.");
    ImGui::PopTextWrapPos();
    ImGui::SeparatorText("Boss (test for one shared boss, play alone)");
    if (ImGui::Button("The boss does the last minute again")) enemies::RequestBossProbe();
    MusicTest(wrap);
    truckseats::Options();
    ImGui::SeparatorText("Passenger's place on the truck (test, play alone)");
    {
        float at[3];
        passenger::Shift(&at[0], &at[1], &at[2]);
        bool changed = ImGui::SliderFloat("Right", &at[0], -2, 2, "%.2f m");
        changed |= ImGui::SliderFloat("Forward", &at[1], -2, 2, "%.2f m");
        changed |= ImGui::SliderFloat("Up", &at[2], -2, 2, "%.2f m");
        if (ImGui::Button("Back to the driver's place")) at[0] = at[1] = at[2] = 0, changed = true;
        if (changed) passenger::SetShift(at[0], at[1], at[2]);
        ImGui::TextDisabled("While you drive a truck: moves where you sit.");
        if (ImGui::Button("A copy of my truck drives my last ride again")) vehicleprobe::RequestRideAgain();
    }
    ImGui::SeparatorText("Places");
    {
        // A name for the next saved spot, or for Rename (the owner, 2026-12-14: delete spots and give them a name).
        static char s_name[48] = "";
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12);
        ImGui::InputTextWithHint("##spotname", "name (optional)", s_name, sizeof(s_name));
        ImGui::SameLine();
        if (ImGui::Button("Save this spot")) teleport::RequestSaveSpot(s_name), s_name[0] = 0;
        // Saved spots survive loading another save (ds2coop-spots.txt): one row each, newest first.
        static std::vector<std::string> spots;
        static int s_frames = 0;
        static int s_confirm = -1;  // the row whose Delete was pressed once
        bool reread = s_frames++ % 60 == 0;
        if (reread) spots = teleport::SavedSpots();
        for (std::size_t i = 0; i < spots.size(); ++i) {
            double xyz[3] = {};
            if (std::sscanf(spots[i].c_str(), "%lf %lf %lf", &xyz[0], &xyz[1], &xyz[2]) != 3) continue;
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::SmallButton("Go")) teleport::RequestGoTo(xyz[0], xyz[1], xyz[2], teleport::SpotArea(spots[i]));
            ImGui::SameLine();
            ImGui::BeginDisabled(!s_name[0]);
            if (ImGui::SmallButton("Rename")) teleport::RenameSpot(spots[i], s_name), s_name[0] = 0, reread = true;
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Type the name above first");
            ImGui::SameLine();
            if (ImGui::SmallButton(s_confirm == int(i) ? "Sure?" : "Delete")) {
                if (s_confirm == int(i)) teleport::DeleteSpot(spots[i]), s_confirm = -1, reread = true;
                else s_confirm = int(i);
            }
            ImGui::SameLine();
            const std::string name = teleport::SpotName(spots[i]);
            if (name.empty()) {
                ImGui::TextUnformatted(spots[i].c_str());
            } else {
                ImGui::TextUnformatted(name.c_str());
                ImGui::SameLine();
                ImGui::TextDisabled("%.0f %.0f %.0f", xyz[0], xyz[1], xyz[2]);
            }
            ImGui::PopID();
        }
        if (reread) spots = teleport::SavedSpots();
        if (const std::string note = teleport::LastNote(); !note.empty()) {
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
            ImGui::TextDisabled("%s", note.c_str());
            ImGui::PopTextWrapPos();
        }
    }

    ImGui::SeparatorText("Characters from cutscenes");
    {
        const std::vector<castload::Entry> cast = castload::List();
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
        if (cast.empty()) ImGui::TextDisabled("None yet: play a cutscene with characters; each one seen is kept here.");
        static bool s_all = false;  // the parts (hair, clothes), things and unnamed ones too
        for (const castload::Entry& c : cast) {
            if (c.name.empty() && !s_all) continue;
            ImGui::PushID(1000 + c.index);
            ImGui::BeginDisabled(c.state.starts_with("loading") || !(c.ready || c.can_load));
            if (ImGui::SmallButton("Wear")) castload::RequestWear(c.index);
            ImGui::SameLine();
            if (ImGui::SmallButton("Load")) castload::RequestLoad(c.index);
            ImGui::EndDisabled();
            ImGui::SameLine();
            static std::unordered_map<std::string, std::array<char, 64>> s_notes;  // by key, while typing
            auto [slot, fresh] = s_notes.try_emplace(c.key);
            if (fresh) std::snprintf(slot->second.data(), slot->second.size(), "%s", c.note.c_str());
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9);
            ImGui::InputTextWithHint("##note", "what is it?", slot->second.data(), slot->second.size());
            if (ImGui::IsItemDeactivatedAfterEdit()) castload::SetNote(c.index, slot->second.data());
            // Name and state as one text: a state of its own after SameLine got the few pixels left and wrapped one letter a
            // line (2026-12-22).
            ImGui::SameLine();
            ImGui::Text("%s  (%s)", c.name.empty() ? c.label.c_str() : c.name.c_str(), c.state.c_str());
            ImGui::PopID();
        }
        if (!cast.empty()) ImGui::Checkbox("Show parts and unnamed ones too", &s_all);
        if (!cast.empty() && ImGui::SmallButton("Remove loaded characters")) castload::RequestRemoveAll();
        if (!cast.empty()) {
            ImGui::SameLine();
            if (ImGui::SmallButton("Take off")) castload::RequestTakeOff();
        }
        // The gear sliders are hidden for now (the owner, 2026-12-21: on to other features); their code stays. Set true to
        // show them again. Saved settings (ds2coop-gear.txt) still apply.
        constexpr bool kShowGearSliders = false;
        if (kShowGearSliders && castload::Wearing()) {  // how your gear sits on it, live
            game::GearTuning t = game::GetGearTuning();
            const float measured = game::MeasuredGearPull();
            static const char* const kGroup[game::kGearGroups] = {"Back and chest", "Arms and hands", "Hips", "Legs and feet"};
            bool changed = false;
            for (int g = 0; g < game::kGearGroups; ++g) {
                ImGui::PushID(2000 + g);
                ImGui::TextUnformatted(kGroup[g]);
                float pull = (t.pull[g] < 0 ? measured : t.pull[g]) * 100.f, up = t.up[g] * 100.f, back = t.back[g] * 100.f;
                if (ImGui::SliderFloat("in toward the body (%)", &pull, 0.f, 100.f, "%.0f")) t.pull[g] = pull / 100.f, changed = true;
                if (ImGui::SliderFloat("up (+) / down (cm)", &up, -30.f, 30.f, "%.1f")) t.up[g] = up / 100.f, changed = true;
                if (ImGui::SliderFloat("back (+) / forward (cm)", &back, -30.f, 30.f, "%.1f")) t.back[g] = back / 100.f, changed = true;
                ImGui::PopID();
            }
            if (changed) game::SetGearTuning(t);
            if (ImGui::SmallButton("Save for this character")) castload::RequestSaveGear();
            ImGui::SameLine();
            if (ImGui::SmallButton("Back to measured")) game::SetGearTuning({});
            ImGui::TextDisabled("Moves your backpack, cargo and gear on the character you wear, as you drag. Measured: %.0f %% in.", measured * 100.f);
        }
        if (const std::string note = castload::LastNote(); !note.empty()) ImGui::TextDisabled("%s", note.c_str());
        ImGui::TextDisabled("Test: Load puts the character 3 m in front of you (T pose). Wear makes you look like it, for the other players too.");
        ImGui::PopTextWrapPos();
    }

    // The powers are hidden for now (the owner, 2026-12-14); their code stays. Set true to show them again.
    constexpr bool kShowPowers = false;
    if constexpr (kShowPowers) {
    ImGui::SeparatorText("Powers");
    if (ImGui::Button("Levitate")) powers::RequestLevitate(1);
    ImGui::SameLine();
    if (ImGui::Button("Levitate (fight 3)")) powers::RequestLevitate(3);
    ImGui::SameLine();
    if (ImGui::Button("Stop levitating")) powers::RequestStopLevitate();
    if (ImGui::Button("Tar dive (15 m ahead)")) powers::RequestTarDive();
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
    if (const std::string note = powers::LastNote(); !note.empty()) ImGui::TextDisabled("%s", note.c_str());
    ImGui::TextDisabled("Levitate turns on the floating chiral particles around you (the Neil fights' effect), not your body. Tar dive starts 1 s after the button (close the menu): you sink, travel hidden and come up ahead.");
    ImGui::PopTextWrapPos();
    }

    // God mode is hidden for now (the owner, 2026-12-12); its code stays (mute.cpp). Set true to show it again.
    constexpr bool kShowGodMode = false;
    if constexpr (kShowGodMode) {
        ImGui::SeparatorText("Testing");
        bool god = v.god;
        if (ImGui::Checkbox("God mode (you take no damage)", &god)) overlay::Request(overlay::Action::god, false, {}, {}, god);
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
        ImGui::TextDisabled("This game only, not saved. Blocks the damage messages to your health; a scripted death may still happen.");
        ImGui::PopTextWrapPos();
    }
}

void Menu(float w, float h) {
    const overlay::View v = overlay::GetView();
    if (g_opened.exchange(false)) {
        Fill(v);
        ImGui::SetNextWindowFocus();
    }
    ImGui::SetNextWindowPos(ImVec2(w * 0.5f, h * 0.5f), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(ImGui::GetFontSize() * 30, 0), ImVec2(w * 0.9f, h * 0.9f));
    bool open = true;
    if (!ImGui::Begin("Wilder Together", &open, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse)) {
        ImGui::End();
        return;
    }
    const float wrap = ImGui::GetFontSize() * 30;
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
    ImGui::TextUnformatted(v.status.c_str());
    ImGui::PopTextWrapPos();
    if (ImGui::BeginTabBar("##tabs")) {
        // Tabs Tests and Inspector taken out, party health and distance moved to Settings (the owner, 2026-12-22).
        if (ImGui::BeginTabItem("Co-op")) {
            MainTab(v, wrap);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Settings")) {
            SettingsTab(v, wrap);
            ImGui::EndTabItem();
        }
        if constexpr (kDevTools) {
            if (ImGui::BeginTabItem("Debug & testing")) {
                DebugTab(v, wrap);
                ImGui::EndTabItem();
            }
        }
        if (bodyparts::kShowTab && ImGui::BeginTabItem("Sam's parts")) {
            bodyparts::Draw(wrap);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }

    ImGui::Separator();
    if (ImGui::Button("Close")) open = false;
    ImGui::SameLine();
    ImGui::TextDisabled("%s or Esc closes the menu. A controller still moves you in the game.", v.toggle.c_str());
    ImGui::End();
    if (!open) g_visible.store(false);
}

// A visible desktop cursor is authoritative, including OS acceleration and DPI.
// Query once per presented frame rather than switching modes for each message.
bool DesktopPointer(HWND window, float w, float h, ImVec2& pos) {
    CURSORINFO ci{sizeof(ci)};
    RECT rect{};
    if (!window || !GetCursorInfo(&ci) || !(ci.flags & CURSOR_SHOWING) || !ci.hCursor ||
        !ScreenToClient(window, &ci.ptScreenPos) || !GetClientRect(window, &rect) ||
        rect.right <= 0 || rect.bottom <= 0) return false;
    pos = ImVec2(w * ci.ptScreenPos.x / rect.right, h * ci.ptScreenPos.y / rect.bottom);
    return true;
}

void FeedInput(HWND window, float w, float h) {
    std::vector<Event> evs;
    AcquireSRWLockExclusive(&g_input_lock);
    evs.swap(g_input);
    ReleaseSRWLockExclusive(&g_input_lock);
    ImGuiIO& io = ImGui::GetIO();
    static ImVec2 cursor(-1, -1);  // the menu's own cursor, moved by the raw mouse (the game holds the real one)
    static bool buttons[3]{};
    if (g_opened.load()) {
        io.ClearInputKeys();
        io.ClearInputMouse();
        for (bool& down : buttons) down = false;
        cursor = ImVec2(-1, -1);
    }
    const bool desktop = DesktopPointer(window, w, h, cursor);
    io.MouseDrawCursor = !desktop;
    if (!desktop && (cursor.x < 0 || cursor.y < 0 || cursor.x >= w || cursor.y >= h))
        cursor = ImVec2(w * 0.5f, h * 0.5f);
    io.AddMousePosEvent(cursor.x, cursor.y);
    for (const Event& e : evs) {
        switch (e.kind) {
            case Event::move:
                if (desktop) break;
                cursor = ImVec2(std::clamp(cursor.x + e.a, 0.0f, w - 1), std::clamp(cursor.y + e.b, 0.0f, h - 1));
                io.AddMousePosEvent(cursor.x, cursor.y);
                break;
            case Event::abs:
                if (desktop) break;
                cursor = ImVec2(e.a / 65535.0f * w, e.b / 65535.0f * h);
                io.AddMousePosEvent(cursor.x, cursor.y);
                break;
            case Event::button:
                // Raw and legacy messages can describe the same transition.
                if (buttons[e.a] != (e.b != 0)) {
                    buttons[e.a] = e.b != 0;
                    io.AddMouseButtonEvent(e.a, buttons[e.a]);
                    if (buttons[e.a]) LOG("[ingame] pointer button %d down at %.0f %.0f (%s)", e.a, cursor.x, cursor.y, desktop ? "system" : "raw");
                }
                break;
            case Event::wheel: io.AddMouseWheelEvent(0, static_cast<float>(e.a) / WHEEL_DELTA); break;
            case Event::key: io.AddKeyEvent(static_cast<ImGuiKey>(e.a), e.b != 0); break;
            case Event::chr: io.AddInputCharacterUTF16(static_cast<ImWchar16>(e.a)); break;
            case Event::focus: io.AddFocusEvent(e.a != 0); break;
        }
    }
}

// One frame of the menu on the back buffer about to be shown.
void Frame(IDXGISwapChain* sc, ID3D12CommandQueue* queue) {
    IDXGISwapChain3* sc3 = nullptr;
    if (FAILED(sc->QueryInterface(IID_PPV_ARGS(&sc3)))) return;
    const UINT index = sc3->GetCurrentBackBufferIndex();
    ID3D12Resource* buffer = nullptr;
    const HRESULT got = sc3->GetBuffer(index, IID_PPV_ARGS(&buffer));
    sc3->Release();
    if (FAILED(got) || !buffer) return;  // not a D3D12 swapchain
    const D3D12_RESOURCE_DESC bd = buffer->GetDesc();
    if (index >= kRtvs || (g.up && (queue != g.queue || bd.Format != g.format))) {
        if (index < kRtvs) {
            LOG("[ingame] the swapchain changed (queue %p, format %d): the renderer starts again", static_cast<void*>(queue),
                static_cast<int>(bd.Format));
            Down();
        }
        if (index >= kRtvs) {
            buffer->Release();
            return;
        }
    }
    if (!g.up && !Up(queue, bd.Format, static_cast<UINT>(bd.Width), bd.Height)) {
        buffer->Release();
        return;
    }
    const float w = static_cast<float>(bd.Width), h = static_cast<float>(bd.Height);
    const float scale = std::clamp(h / 1080.0f, 1.0f, 3.0f);
    if (scale != g.scale) {
        g.scale = scale;
        ImGuiStyle& s = ImGui::GetStyle();
        s = g_base_style;
        s.ScaleAllSizes(scale);
        s.FontScaleMain = scale;
    }
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(w, h);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    io.DeltaTime = std::clamp(static_cast<float>(now.QuadPart - g_last.QuadPart) / static_cast<float>(g_qpf.QuadPart),
                              1e-4f, 0.25f);
    g_last = now;
    DXGI_SWAP_CHAIN_DESC desc{};
    sc->GetDesc(&desc);
    const bool menu = g_visible.load();
    if (menu) FeedInput(desc.OutputWindow, w, h);
    else io.MouseDrawCursor = false;

    ImGui_ImplDX12_NewFrame();
    ImGui::NewFrame();
    nametag::Draw();
    truckseats::Draw();
    party::Draw();
    if (!menu) perks::Draw(), abilities::Draw(), binds::Draw(), selfcheck::Draw();
    if (menu) Menu(w, h);
    ImGui::Render();

    const UINT slot = g.frame++ % kFrames;
    if (!WaitFence(g.alloc_done[slot])) {
        buffer->Release();
        return Fail("waiting for the GPU", E_FAIL);
    }
    g.alloc[slot]->Reset();
    g.list->Reset(g.alloc[slot], nullptr);
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = buffer;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    g.list->ResourceBarrier(1, &b);
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = g.rtv_heap->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += SIZE_T(index) * g.rtv_step;
    g.dev->CreateRenderTargetView(buffer, nullptr, rtv);
    g.list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    g.list->SetDescriptorHeaps(1, &g.srv_heap);
    ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), g.list);
    std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
    g.list->ResourceBarrier(1, &b);
    g.list->Close();
    ID3D12CommandList* lists[] = {g.list};
    queue->ExecuteCommandLists(1, lists);
    queue->Signal(g.fence, ++g.fence_value);
    g.alloc_done[slot] = g.fence_value;
    buffer->Release();
}

// No C++ unwinding in here (an access fault in a frame turns the menu off instead of taking the game down).
bool SafeFrame(IDXGISwapChain* sc, ID3D12CommandQueue* queue) {
    __try {
        Frame(sc, queue);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}  // namespace

void Install(bool on) {
    g_on.store(on);
    LOG("[ingame] %s", on ? "on: the menu key opens the co-op menu inside the game once its swapchain is seen"
                          : "off (ingame_menu=0): the menu key opens the co-op window");
}

bool Ready() { return g_on.load() && g_ready.load() && !g_failed.load(); }
bool Visible() { return g_visible.load(); }

void Toggle() {
    if (!Ready()) return;
    const bool open = !g_visible.load();
    if (open) {
        AcquireSRWLockExclusive(&g_input_lock);
        g_input.clear();
        ReleaseSRWLockExclusive(&g_input_lock);
        g_opened.store(true);
    }
    g_visible.store(open);
    LOG("[ingame] the menu in the game is %s", open ? "open" : "closed");
}

void NoteSwapchain(void* chain, IUnknown* device) {
    if (!chain || !device) return;
    ID3D12CommandQueue* q = nullptr;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&q))) || !q) return;  // a D3D11 swapchain (not the game's)
    AcquireSRWLockExclusive(&g_chains_lock);
    ID3D12CommandQueue*& slot = g_chains[chain];
    std::swap(slot, q);  // a new swapchain at an old one's address: the old queue's reference is let go
    ReleaseSRWLockExclusive(&g_chains_lock);
    if (q) q->Release();
    LOG("[ingame] a D3D12 swapchain %p was made on queue %p", chain, static_cast<void*>(QueueOf(chain)));
}

void OnPresent(void* chain, UINT flags) {
    if (!g_on.load(std::memory_order_relaxed) || g_failed.load(std::memory_order_relaxed) || (flags & DXGI_PRESENT_TEST))
        return;
    ID3D12CommandQueue* queue = QueueOf(chain);
    if (!queue) {
        // Not seen being made (2026-12-11 23:25: Streamline made it on a path the factory hooks do not see). A D3D12
        // swapchain's GetDevice gives the queue it was made with.
        static std::atomic<void*> s_not_d3d12{nullptr};  // the last chain whose GetDevice gave no queue (not asked again)
        IUnknown* dev = nullptr;
        auto* sc = static_cast<IDXGISwapChain*>(chain);
        if (s_not_d3d12.load() != chain) {
            if (FAILED(sc->GetDevice(__uuidof(ID3D12CommandQueue), reinterpret_cast<void**>(&dev))) || !dev) {
                s_not_d3d12.store(chain), dev = nullptr;
                Diagnose(sc);
                HookEcl(sc);
            }
        } else if (ID3D12CommandQueue* last = t_last_direct) {
            // the DIRECT queue that submitted last on this thread, if it is on the back buffer's device
            ID3D12Resource* b = nullptr;
            ID3D12Device *bd = nullptr, *qd = nullptr;
            if (SUCCEEDED(sc->GetBuffer(0, IID_PPV_ARGS(&b))) && b && SUCCEEDED(b->GetDevice(IID_PPV_ARGS(&bd))) &&
                SUCCEEDED(last->GetDevice(IID_PPV_ARGS(&qd))) && bd == qd) {
                NoteSwapchain(chain, last);
                queue = QueueOf(chain);
                if (queue) LOG("[ingame] swapchain %p: its queue %p is the one that submitted last on the present thread",
                               chain, static_cast<void*>(queue));
            }
            if (b) b->Release();
            if (bd) bd->Release();
            if (qd) qd->Release();
        }
        if (dev) {
            NoteSwapchain(chain, dev);  // takes its own reference
            dev->Release();
            queue = QueueOf(chain);
            if (queue) LOG("[ingame] swapchain %p: its queue %p read from the swapchain itself", chain, static_cast<void*>(queue));
        }
    }
    if (!queue) {
        static std::atomic<void*> s_told{nullptr};
        static std::atomic<int> s_times{0};
        if (s_told.exchange(chain) != chain && s_times.fetch_add(1) < 5)
            LOG("[ingame] swapchain %p presents but was not seen being made (made before the mod's hook, or not by "
                "D3D12): the menu is not drawn on it", chain);
        return;
    }
    if (!g_ready.exchange(true)) LOG("[ingame] the game's swapchain %p presents: the menu can open", chain);
    if (!g_visible.load(std::memory_order_relaxed) && !party::Visible() && !rescue::Visible() && !nametag::Visible() && !perks::Visible() && !abilities::Visible() && !binds::Visible() && !truckseats::Visible() && !selfcheck::Visible()) return;
    AcquireSRWLockExclusive(&g_gpu_lock);
    const bool ok = SafeFrame(static_cast<IDXGISwapChain*>(chain), queue);
    if (!ok) {
        g_failed.store(true);
        g_visible.store(false);
        LOG("[ingame] a fault while drawing the menu: the menu in the game is off for this run");
        overlay::ShowWindowInstead();
    }
    ReleaseSRWLockExclusive(&g_gpu_lock);
}

void BeforeResize(void* chain) {
    (void)chain;
    AcquireSRWLockExclusive(&g_gpu_lock);
    if (g.up && !WaitFence(g.fence_value)) LOG("[ingame] the GPU did not finish the menu's frame before a resize");
    ReleaseSRWLockExclusive(&g_gpu_lock);
}

// Collect relative motion for hidden-cursor gameplay. Process buttons in either mode.
void OverlayMouse(const RAWMOUSE& mouse) {
    if (mouse.usFlags & MOUSE_MOVE_ABSOLUTE)
        Push({Event::abs, static_cast<int>(mouse.lLastX), static_cast<int>(mouse.lLastY)});
    else if (mouse.lLastX || mouse.lLastY)
        Push({Event::move, static_cast<int>(mouse.lLastX), static_cast<int>(mouse.lLastY)});
    for (int i = 0; i < 3; ++i) {
        if (mouse.usButtonFlags & (RI_MOUSE_LEFT_BUTTON_DOWN << (2 * i))) Push({Event::button, i, 1});
        if (mouse.usButtonFlags & (RI_MOUSE_LEFT_BUTTON_UP << (2 * i))) Push({Event::button, i, 0});
    }
}

bool OnMessage(HWND w, UINT msg, WPARAM wp, LPARAM lp, LRESULT* result) {
    if (msg == WM_KEYDOWN && wp == VK_BACK && !(lp & (1ll << 30)) && !Visible() &&
        party::Visible() && GetForegroundWindow() == w) party::Withdraw();
    if (msg == WM_KEYDOWN && !(lp & (1ll << 30)) && !Visible() && GetForegroundWindow() == w && selfcheck::OnKey(static_cast<int>(wp))) return false;
    if (msg == WM_KEYDOWN && !(lp & (1ll << 30)) && !Visible() && GetForegroundWindow() == w) likes::OnKey(static_cast<int>(wp)), abilities::OnKey(static_cast<int>(wp)), binds::OnKey(static_cast<int>(wp));
    // Observe F3 without consuming it. Ignore keyboard auto-repeat and inactive windows.
    if (msg == WM_KEYDOWN && wp == VK_F3 && !(lp & (1ll << 30)) && w == GetForegroundWindow())
        inspector::Mark();
    if (!g_visible.load(std::memory_order_relaxed)) return false;
    switch (msg) {
        case WM_INPUT: {
            RAWINPUT ri{};
            UINT size = sizeof(ri);
            if (GET_RAWINPUT_CODE_WPARAM(wp) == RIM_INPUT && GetForegroundWindow() == w) {
                const UINT bytes = GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT, &ri, &size, sizeof(RAWINPUTHEADER));
                if (bytes != UINT(-1) && bytes >= sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE) &&
                    ri.header.dwType == RIM_TYPEMOUSE) {
                    OverlayMouse(ri.data.mouse);
                }
            }
            *result = DefWindowProcW(w, msg, wp, lp);
            return true;
        }
        case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_MBUTTONDOWN:
        case WM_MBUTTONUP: case WM_LBUTTONDBLCLK: case WM_RBUTTONDBLCLK: {
            const bool down = msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN ||
                              msg == WM_LBUTTONDBLCLK || msg == WM_RBUTTONDBLCLK;
            const int button = (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP || msg == WM_LBUTTONDBLCLK) ? 0
                               : (msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP || msg == WM_RBUTTONDBLCLK) ? 1
                                                                                                         : 2;
            Push({Event::button, button, down ? 1 : 0});
            *result = 0;
            return true;
        }
        case WM_MOUSEWHEEL:
            Push({Event::wheel, GET_WHEEL_DELTA_WPARAM(wp), 0});
            *result = 0;
            return true;
        case WM_MOUSEMOVE:  // ignore DS2 recentering and duplicate motion
            *result = 0;
            return true;
        case WM_KEYDOWN: case WM_SYSKEYDOWN: case WM_KEYUP: case WM_SYSKEYUP: {
            const bool down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
            if (msg == WM_KEYDOWN && !(lp & (1ll << 30)) && GetTickCount64() < g_pick_until) {  // PowerKey waits
                if (wp != VK_ESCAPE) g_picked = static_cast<int>(wp);
                g_pick_until = 0;
                *result = 0;
                return true;
            }
            if (wp == VK_ESCAPE) {
                if (down) {
                    g_visible.store(false);
                    LOG("[ingame] Esc: the menu in the game is closed");
                }
                *result = 0;
                return true;
            }
            if (const ImGuiKey k = KeyOf(wp); k != ImGuiKey_None) Push({Event::key, static_cast<int>(k), down ? 1 : 0});
            *result = 0;
            return true;
        }
        case WM_CHAR: case WM_SYSCHAR:
            if (wp >= 0x20 && wp != 0x7F) Push({Event::chr, static_cast<int>(wp), 0});
            *result = 0;
            return true;
        case WM_ACTIVATEAPP:
            if (!wp) {
                g_visible.store(false);
                LOG("[ingame] the game lost focus: the menu in the game is closed");
            }
            return false;  // the game handles it too
        default:
            return false;
    }
}

}  // namespace ds2coop::ingame
