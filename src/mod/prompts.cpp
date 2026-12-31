#include "mod/prompts.hpp"

#include <windows.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <set>
#include <string>
#include <utility>

#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/ingame.hpp"
#include "mod/log.hpp"
#include "mod/passenger.hpp"

namespace ds2coop::prompts {
namespace {

constexpr int kActions = 0x16B, kLines = 8;
constexpr int kUse = 168;     // "Use Vehicle"
constexpr int kRepair = 193;  // the line "Repair Vehicle": held R. Ours is the same key, tapped
// The list's buffer: a mode at +0x5E8 (0: the plain list), its lines from +0x28.
constexpr std::size_t kMode = 0x5E8, kFirst = 0x28, kLine = 0xB8;
// A line: number of its text, kind of prompt, state of the text, then the key's icon (device, action, state), and whether it is shown.
constexpr std::size_t kText = 0x0, kKind = 0x4, kTextState = 0x8, kDevice = 0xC, kAction = 0x10, kIconState = 0x14, kShown = 0x8C;
constexpr std::size_t kIcons = 0x18;  // two icons, from kDevice on
constexpr std::uint32_t kOurs = 0x7C0;  // no kind of the game's
constexpr std::uint8_t kNoText = 0xF9;
// The player's keys, one bit per action. The menus and this list have a set of their own (0x1477BB0): changing that one does nothing here.
constexpr std::size_t kHeld = 0x274, kPressed = 0x2A4, kReleased = 0x2D4;
// Seconds each was held up to the last frame, counted (0xF68750) before our hook from the real keys only. "Use Vehicle" answers when it
// is let go after more than 0 and less than 0.2 s: with 0 there our presses did nothing (run 2026-12-28 11:57:24).
constexpr std::size_t kHeldSeconds = 0x9D0;
constexpr unsigned long long kPressMs = 3000, kTapMs = 400, kPushMs = 100;

std::atomic<Ride> g_offer{Ride::none};
std::atomic<Seat> g_seat{Seat::none};
std::atomic<unsigned long long> g_ride_ms{0};  // R was pressed
std::atomic<Ride> g_up{Ride::none};  // our line is up
// The last actions pressed, for the log when you get in: the time << 16 | the action.
std::atomic<unsigned long long> g_pressed[16];
std::atomic<unsigned> g_presses{0};
std::mutex g_log_lock;
std::set<std::pair<int, std::string>> g_logged;

template <class T>
T& At(void* base, std::size_t off) { return *reinterpret_cast<T*>(static_cast<char*>(base) + off); }

// The game fills the list anew each time; then the line is ours.
using BuildFn = void(__fastcall*)(void* actions);
BuildFn g_build = nullptr;
char** g_owner = nullptr;
void __fastcall BuildDetour(void* actions) {
    g_build(actions);
    char* const list = *g_owner ? *reinterpret_cast<char**>(*g_owner + 0x18) : nullptr;
    if (!list || At<int>(list, kMode) != 0) return void(g_up = Ride::none);
    const Ride offer = g_offer;
    char *use_line = nullptr, *free_line = nullptr;
    for (int i = 0; i < kLines; ++i) {
        char* const line = list + kFirst + i * kLine;
        if (!At<std::uint8_t>(line, kShown)) {
            if (!free_line) free_line = line;
        } else if (At<int>(line, kAction) == kUse) {
            use_line = line;
        }
    }
    // In place of "Use Vehicle", or in the first free line (the game has just emptied it).
    if (use_line && offer == Ride::taken) At<std::uint8_t>(use_line, kShown) = 0;
    char* const ours = !use_line || offer == Ride::none || offer == Ride::taken ? nullptr : offer == Ride::driven ? use_line : free_line;
    if (ours) {
        std::memmove(ours + kDevice, use_line + kDevice, kIcons);
        At<std::uint32_t>(ours, kText) = 0;
        At<std::uint32_t>(ours, kKind) = kOurs;
        At<std::uint8_t>(ours, kTextState) = kNoText;
        At<int>(ours, kAction) = kRepair;
        At<int>(ours, kIconState) = 0;
        At<std::uint8_t>(ours, kShown) = 1;
    }
    const Ride up = ours ? offer : Ride::none;
    if (up != g_up.exchange(up)) LOG("[prompt] ride along line: %s", up == Ride::none ? "gone" : up == Ride::driven ? "shown" : "shown, empty truck");
}

void SetWords(void* text, const char* words) {
    const auto& a = game::Get();
    void* s = nullptr;
    reinterpret_cast<void*(__fastcall*)(void**, const char*, int)>(a.string_from_chars)(&s, words, static_cast<int>(std::strlen(words)));
    reinterpret_cast<void*(__fastcall*)(void*, void**)>(a.string_assign)(text, &s);
    reinterpret_cast<void(__fastcall*)(void**)>(a.string_release)(&s);
}

using TextFn = void*(__fastcall*)(void* drawn, void* out, int line);
TextFn g_text = nullptr;
void* __fastcall TextDetour(void* drawn, void* out, int index) {
    void* const r = g_text(drawn, out, index);
    char* const list = At<char*>(drawn, 0x8);
    if (!list || index < 0 || index >= kLines) return r;
    char* const line = list + kFirst + index * kLine;
    const bool ours = At<std::uint32_t>(line, kKind) == kOurs;
    if (ours) SetWords(out, "Ride along");
    const int action = At<int>(line, kAction);
    const char* words = At<const char*>(out, 0);
    std::lock_guard<std::mutex> l(g_log_lock);
    if (words && g_logged.size() < 300 && g_logged.emplace(action, words).second)
        LOG("[prompt] line %d: action %d, kind 0x%X, text %u, device %u, state %d: %s", index, action, At<std::uint32_t>(line, kKind), At<std::uint32_t>(line, kText),
            At<std::uint8_t>(line, kDevice), At<int>(line, kIconState), words);
    return r;
}

bool HeldR() {
    if (ingame::Visible() || !(GetAsyncKeyState('R') & 0x8000)) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

// Each frame, once the player's held keys are read: works out from them and the last ones what was pressed and let go.
using KeysFn = void(__fastcall*)(void* player, void* before);
KeysFn g_keys = nullptr;
void __fastcall KeysDetour(void* player, void* before) {
    static std::atomic<unsigned long long> s_r_down{0}, s_push{0};  // R went down with the line up; "Use Vehicle" is held for you
    static std::atomic<bool> s_r_was{false}, s_pushing{false}, s_keyboard{false};
    const Ride up = g_offer == Ride::none ? Ride::none : g_up.load();
    auto& held = At<std::uint32_t>(player, kHeld + kUse / 32 * 4);
    constexpr std::uint32_t kBit = 1u << (kUse % 32);
    if (held & kBit) g_ride_ms = 0;  // its own key: not a ride
    const Seat seat = g_seat;
    static std::atomic<bool> s_refused{false};
    if (const bool refused = seat == Seat::drives && (held & kBit); refused != s_refused.exchange(refused) && refused) LOG("[prompt] getting out refused: the truck drives");
    if (up == Ride::driven || g_offer == Ride::taken || seat == Seat::drives) held &= ~kBit;
    const unsigned long long now = GetTickCount64();
    // A tap only: held, it repairs the vehicle. The game sets the action's bit for the keyboard and the controller alike (0xF67B10 and
    // 0xF67ED0 fill +0x67E0 together), so this is the button that the line shows. R itself too: in the seat the action may not be on it.
    const bool r = HeldR(), key = r || (!ingame::Visible() && (At<std::uint32_t>(player, kHeld + kRepair / 32 * 4) >> (kRepair % 32) & 1));
    if (key != s_r_was.exchange(key)) {
        if (key) {
            s_keyboard = r;
            s_r_down = up != Ride::none || seat == Seat::stands ? now : 0;
        } else if (const auto since = s_r_down.exchange(0); since && now - since < kTapMs && (up != Ride::none || seat == Seat::stands)) {
            s_push = now;
            if (seat == Seat::none) g_ride_ms = now;
            LOG("[prompt] %s tapped: %s", s_keyboard ? "R" : "the line's button", seat == Seat::none ? "ride along" : "get out");
        }
    }
    const bool push = now - s_push < kPushMs, let_go = s_pushing.exchange(push) && !push;
    if (push) held |= kBit;
    if (let_go) At<float>(player, kHeldSeconds + kUse * 4) = kPushMs / 1000.0f;
    g_keys(player, before);
    if (seat == Seat::stands && (At<std::uint32_t>(player, kPressed + kUse / 32 * 4) & kBit)) passenger::GetOut();
    if (let_go) LOG("[prompt] use vehicle let go for you: the game took it as let go %d", (At<std::uint32_t>(player, kReleased + kUse / 32 * 4) & kBit) != 0);
    for (int k = 0; k < (kActions + 31) / 32; ++k) {
        std::uint32_t hit = At<std::uint32_t>(player, kPressed + k * 4);
        for (unsigned long b = 0; _BitScanForward(&b, hit); hit &= hit - 1) g_pressed[g_presses++ % 16] = now << 16 | (k * 32 + b);
    }
}

}  // namespace

void Install() {
    const auto& a = game::Get();
    if (!a.prompt_lines_build || !a.prompt_line_text || !a.player_keys_step || !a.string_from_chars || !a.string_assign || !a.string_release) return;
    // Its own way to the list: mov rax, [rip + n] at +0x28.
    const auto* load = static_cast<const std::uint8_t*>(a.prompt_lines_build) + 0x28;
    if (std::memcmp(load, "\x48\x8B\x05", 3) != 0) return void(LOG("[prompt] off: the list was not found"));
    std::int32_t n = 0;
    std::memcpy(&n, load + 3, 4);
    g_owner = reinterpret_cast<char**>(const_cast<std::uint8_t*>(load) + 7 + n);
    hooks::Create("prompt_lines_build", reinterpret_cast<BuildFn>(a.prompt_lines_build), &BuildDetour, &g_build);
    hooks::Create("prompt_line_text", reinterpret_cast<TextFn>(a.prompt_line_text), &TextDetour, &g_text);
    hooks::Create("player_keys_step", reinterpret_cast<KeysFn>(a.player_keys_step), &KeysDetour, &g_keys);
    LOG("[prompt] the list of prompts is watched: %d", g_build && g_text && g_keys);
}

void OfferRide(Ride ride) { g_offer = ride; }
void SetSeat(Seat seat) { g_seat = seat; }

bool RideAsked() {
    const auto at = g_ride_ms.load();
    return at && GetTickCount64() - at <= kPressMs;
}

bool TakeRide() {
    const bool asked = RideAsked();
    g_ride_ms = 0;
    return asked;
}

void GotIn() {
    std::string all;
    const unsigned long long now = GetTickCount64();
    for (const auto& p : g_pressed)
        if (const auto v = p.load(); v && now - (v >> 16) < 5000) all += " " + std::to_string(v & 0xFFFF) + " (" + std::to_string(now - (v >> 16)) + " ms ago)";
    LOG("[prompt] you got in; actions pressed before it:%s", all.empty() ? " none" : all.c_str());
}

}  // namespace ds2coop::prompts
