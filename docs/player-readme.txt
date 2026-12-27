Wilder Together: co-op for DEATH STRANDING 2 (PC)

Everybody needs the same game version and the same build of this mod.
Turn off DLSS Frame Generation (upscaling is fine).

Install
  Copy version.dll next to DS2.exe. The first start makes ds2coop.ini there.
  Remove: delete version.dll, ds2coop.ini and the ds2coop-logs folder.

Play
  1. Load into the world and press Delete: the co-op menu.
  2. Host: pick Host, Connect. Allow it if Windows Firewall asks.
  3. Guests: pick Join, Connect. On the same network the host is found by itself. Over the internet type the host's
     address first (Tailscale, or the public IP with UDP port 47823 forwarded).
  Over Steam (new; the game from Steam, signed in): the host ticks "Friends can join over Steam", presses Connect, and
  invites a friend or copies the code, which the friend pastes as the host's address. No port or VPN is needed.

Good to know
  - Without a join_code, anyone who can reach the host's port can join: host only for people you trust.
  - Your saves, host or guest, are copied first: Documents\DEATH STRANDING 2 - ON THE BEACH\ds2coop-backups (the newest 5, the last of each of 7 days, and the first).
  - Each run writes a log into ds2coop-logs. The mod sends it nowhere; the launcher's "Send logs" does, when you press it.
  - ds2coop-linktest.exe checks the connection between two PCs without the game.

A fan project, not made or supported by the game's makers.
License: GNU GPL version 3 (LICENSE.txt), without any warranty. Libraries: THIRD-PARTY-NOTICES.txt.
