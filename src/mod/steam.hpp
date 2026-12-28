// Includes code from Stranded Together 2 by TrollTaylor, https://github.com/TrollTaylor/stranded-together-2
#pragma once
// Joining over Steam: the link's datagrams through ISteamNetworkingMessages, by the game's own steam_api64.dll. No port to open and no
// VPN; every player needs the game running through Steam, signed in. The host switches it on in the co-op menu and gives friends a code
// (join_code::SteamAddress) or an invitation. Off, or without Steam, nothing here sends: LAN and direct IP work as before.
// Adapted from Stranded Together 2, Copyright (C) 2026 TrollTaylor and contributors, GPL-3.0: see THIRD-PARTY-NOTICES.txt.
#include <cstdint>
#include <string>

#include "net/link.hpp"

namespace ds2coop::steam {

net::SteamLine& Line();    // for LinkConfig::steam; sends and receives nothing until Steam is ready
void Tick();               // game thread, each frame: finds Steam once the game has started it, then listens for accepted invitations
std::uint64_t Me();        // this account's Steam id, 0 until Steam is ready
std::string Problem();     // why Steam cannot be used now, for the player; "" when it can
void Invite(const std::string& address);  // opens Steam's own dialog to pick a friend; the friend gets `address` (a Steam address)

}  // namespace ds2coop::steam
