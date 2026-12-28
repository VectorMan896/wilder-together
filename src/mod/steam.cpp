// Includes code from Stranded Together 2 by TrollTaylor, https://github.com/TrollTaylor/stranded-together-2
// Copyright (C) 2026 TrollTaylor and contributors, GPL-3.0. Used here, changed for this mod: the Steam transport and the join address (native/net). Details: THIRD-PARTY-NOTICES.txt.
// Adapted from Stranded Together 2 (native/net/steam_transport.cpp at 284ff4d), Copyright (C) 2026 TrollTaylor and contributors, GPL-3.0.
// Changed 2026-12-26 for this mod: see THIRD-PARTY-NOTICES.txt.
// The code never goes into the friends list (rich presence): every friend could join with it.
#include "mod/steam.hpp"

#include <windows.h>

#include <atomic>
#include <cstddef>
#include <cstring>
#include <type_traits>

#include "mod/log.hpp"
#include "mod/overlay.hpp"
#include "net/join_code.hpp"

namespace ds2coop::steam {
namespace {

// Layouts from Valve's public Steamworks headers.
#pragma pack(push, 1)
struct Identity {
    std::int32_t type = 0, size = 0;
    union {
        std::uint64_t steam;
        std::uint8_t raw[128];
    } u{};
};
#pragma pack(pop)
static_assert(sizeof(Identity) == 136);
constexpr std::int32_t kIdentitySteam = 16;
struct Message {
    void* data;
    std::int32_t size;
    std::uint32_t connection;
    Identity peer;
    // more follows; released through the API
};
static_assert(offsetof(Message, peer) == 16);
constexpr int kChannel = 0x4432;                                 // ours ("D2"); the game's own messages are on others
constexpr int kUnreliableNoNagle = 1, kAutoRestart = 32;
constexpr int kSessionRequest = 1251, kJoinRequested = 337;      // callback numbers
static_assert(net::kMaxPayload + 64 <= 1200);                    // Steam's limit for an unreliable message in one packet

Identity Id(std::uint64_t steam) {
    Identity i;
    i.type = kIdentitySteam;
    i.size = 8;
    i.u.steam = steam;
    return i;
}

// Steam's callback object: the same virtual functions in the same order as in steam_api_common.h.
class CallbackBase {
public:
    virtual void Run(void* p) = 0;
    virtual void Run(void* p, bool io_failure, std::uint64_t call) = 0;
    virtual int GetCallbackSizeBytes() = 0;
    std::uint8_t flags = 0;
    int id = 0;
};

struct Api {
    void* (*Messages)();
    void* (*Utils)();
    void* (*User)();
    void* (*Friends)();
    int (*Send)(void*, const Identity&, const void*, std::uint32_t, int, int);
    int (*Receive)(void*, int, Message**, int);
    bool (*Accept)(void*, const Identity&);
    void (*Release)(Message*);
    void (*InitRelay)(void*);
    std::uint64_t (*SteamId)(void*);
    bool (*LoggedOn)(void*);
    void (*InviteDialog)(void*, const char*);
    void (*Register)(CallbackBase*, int);
} api;
void *messages, *utils, *user, *friends;  // written before g_me
std::atomic<std::uint64_t> g_me{0};
std::atomic<bool> g_strangers{false};

class SessionRequest final : public CallbackBase {
    void Run(void* p) override {
        const auto* from = static_cast<const Identity*>(p);
        if (from->type != kIdentitySteam || !g_strangers) return;
        // Whoever it is, the link answers only a guest with the code.
        LOG("[steam] %s asks to connect: %s", net::SteamName(from->u.steam).c_str(),
            api.Accept(messages, Id(from->u.steam)) ? "heard" : "Steam did not open the line");
    }
    void Run(void* p, bool, std::uint64_t) override { Run(p); }
    int GetCallbackSizeBytes() override { return sizeof(Identity); }
};

class JoinRequested final : public CallbackBase {
    void Run(void* p) override {
        char text[257]{};
        std::memcpy(text, static_cast<const char*>(p) + 8, 256);  // after the friend's id
        const std::string address = join_code::FromInvite(text);
        LOG("[steam] an invitation was accepted%s", address.empty() ? ", but it has no code of this mod" : ": joining");
        if (!address.empty()) overlay::Request(overlay::Action::connect, true, address, std::to_string(overlay::GetView().port));
    }
    void Run(void* p, bool, std::uint64_t) override { Run(p); }
    int GetCallbackSizeBytes() override { return 264; }
};

// The first function steam_api64.dll does not have, or null.
const char* Find(HMODULE dll) {
    const char* missing = nullptr;
    const auto get = [&](auto& f, const char* name) {
        f = reinterpret_cast<std::remove_reference_t<decltype(f)>>(reinterpret_cast<void*>(GetProcAddress(dll, name)));
        if (!f && !missing) missing = name;
    };
    get(api.Messages, "SteamAPI_SteamNetworkingMessages_SteamAPI_v002");
    get(api.Utils, "SteamAPI_SteamNetworkingUtils_SteamAPI_v004");
    get(api.User, "SteamAPI_SteamUser_v023");
    get(api.Friends, "SteamAPI_SteamFriends_v017");
    get(api.Send, "SteamAPI_ISteamNetworkingMessages_SendMessageToUser");
    get(api.Receive, "SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel");
    get(api.Accept, "SteamAPI_ISteamNetworkingMessages_AcceptSessionWithUser");
    get(api.Release, "SteamAPI_SteamNetworkingMessage_t_Release");
    get(api.InitRelay, "SteamAPI_ISteamNetworkingUtils_InitRelayNetworkAccess");
    get(api.SteamId, "SteamAPI_ISteamUser_GetSteamID");
    get(api.LoggedOn, "SteamAPI_ISteamUser_BLoggedOn");
    get(api.InviteDialog, "SteamAPI_ISteamFriends_ActivateGameOverlayInviteDialogConnectString");
    get(api.Register, "SteamAPI_RegisterCallback");
    return missing;
}

class RealLine final : public net::SteamLine {
public:
    void Open(bool strangers) override {
        g_strangers = strangers;
        relay_ = false;
    }
    void Send(std::uint64_t to, const std::uint8_t* data, std::size_t size) override {
        if (!Ready() || to == g_me) return;
        api.Send(messages, Id(to), data, static_cast<std::uint32_t>(size), kUnreliableNoNagle | kAutoRestart, kChannel);
    }
    std::size_t Receive(std::uint64_t* from, std::uint8_t* data, std::size_t room) override {
        if (!Ready()) return 0;
        Message* m = nullptr;
        while (api.Receive(messages, kChannel, &m, 1) == 1 && m) {
            const std::size_t n = m->size > 0 ? static_cast<std::size_t>(m->size) : 0;
            const bool good = n && n <= room && m->peer.type == kIdentitySteam;
            if (good) *from = m->peer.u.steam, std::memcpy(data, m->data, n);
            api.Release(m);
            if (good) return n;
        }
        return 0;
    }

private:
    // Steam's relays are asked for only once a session uses Steam.
    bool Ready() {
        if (!g_me) return false;
        if (!relay_) api.InitRelay(utils), relay_ = true;
        return true;
    }
    bool relay_ = false;
} g_line;

}  // namespace

net::SteamLine& Line() { return g_line; }

std::uint64_t Me() { return g_me; }

void Tick() {
    static ULONGLONG s_next = 0;
    static bool s_off = false;
    if (g_me || s_off || GetTickCount64() < s_next) return;
    s_next = GetTickCount64() + 1000;
    const HMODULE dll = GetModuleHandleW(L"steam_api64.dll");
    if (!dll) return;
    if (const char* missing = Find(dll)) {
        LOG("[steam] this game's steam_api64.dll has no %s: joining over Steam is off", missing);
        s_off = true;
        return;
    }
    // Null until the game has started Steam.
    if (!(user = api.User()) || !(messages = api.Messages()) || !(utils = api.Utils()) || !(friends = api.Friends())) return;
    const std::uint64_t me = api.SteamId(user);
    if (!me) return;
    // Never taken back: Steam keeps the pointers.
    static SessionRequest s_request;
    static JoinRequested s_join;
    api.Register(&s_request, kSessionRequest);
    api.Register(&s_join, kJoinRequested);
    g_me = me;
    LOG("[steam] ready as %s, %s", net::SteamName(me).c_str(), api.LoggedOn(user) ? "signed in" : "not signed in");
}

std::string Problem() {
    if (!g_me) return "Steam is not running with this game.";
    return api.LoggedOn(user) ? "" : "Steam is offline: sign in to use it.";
}

void Invite(const std::string& address) {
    if (Problem().empty()) api.InviteDialog(friends, (std::string(join_code::kInvite) + address).c_str());
}

}  // namespace ds2coop::steam
