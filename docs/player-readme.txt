Wilder Together: co-op for DEATH STRANDING 2 (PC)

THIS IS A TEST BUILD. Many features are new and were tested by a few people only, mostly with two games on one PC; some
not at all. Cargo may vanish or double, a mission may fail or get stuck, scenes may not play for everyone, and the game
may crash. YOUR SAVE CAN BE DAMAGED: use a spare save, and keep a copy of your own. Story co-op is tested up to the
fourth order only. If something breaks, send us the logs of both players, what you were doing, and who was the host.

Everybody needs the same game version and the same build of this mod.
Turn off DLSS Frame Generation (upscaling is fine).

Install
  Copy version.dll next to DS2.exe. The first start makes the folder ds2coop there: settings, logs and
  everything else of the mod are in it.
  Remove: delete version.dll and the ds2coop folder. The folder also holds what other players built in your world.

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
  - Each run writes a log into ds2coop\ds2coop-logs. The mod sends it nowhere; the launcher's "Send logs" does, when you press it.
  - ds2coop-linktest.exe checks the connection between two PCs without the game.

A fan project, not made or supported by the game's makers.
License: GNU GPL version 3 (LICENSE.txt), without any warranty. Libraries: THIRD-PARTY-NOTICES.txt.
