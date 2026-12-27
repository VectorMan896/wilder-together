<p align="center"><img src="docs/logo.jpeg" alt="Wilder Together" width="200"></p>

# Wilder Together

Co-op for DEATH STRANDING 2: ON THE BEACH on PC: up to four porters in one world, over your home network, a VPN such as Tailscale, or direct IP.
It does not use Steam's or Epic's networking. (`ds2coop` is its code name: the settings file and the logs keep that name.)

**Status (December 2026): in testing, not released to the public yet.** Two and three players have played it together; four is not tested.
Newest published build: `b0bcffe`, a test build (in the launcher: Settings, Test builds).

This is a fan project. It is not made, approved or supported by Kojima Productions, Sony or any other owner of the game. You need your own copy of the game,
and nothing of the game's files is in here.

## What it does

- **See each other:** body, animations, suit, gear, backpack and cargo, with name tags and an outline in each player's colour.
- **One world, the host's:** cargo on the floor, orders, structures, roads, signs, MULEs, weather and time of day. How far each of these is differs: the open issues say what is missing.
- **Play as another character** (Fragile, Tomorrow, Rainy, Higgs and more), some with a power on a key you choose.
- **Your saves:** your saves, host or guest, are copied before a session writes to them (`Documents\DEATH STRANDING 2 - ON THE BEACH\ds2coop-backups`: the newest 5, the last of each of 7 days, and the first are kept).

Still separate in each world: BTs, mechs, animals, sandstorms, floods and fires, mines, and most boss fights.

## Credits

**[Sam's Dooms - Teleportation and Tar transport](https://www.nexusmods.com/deathstranding2onthebeach/mods/123) by Osiyossmusic**
([Osi & Yoss Music](https://osiyossmusic.com/)). Wilder Together uses knowledge from it, with the author's kind permission, for Tomorrow's travel under
the ground: what keeps her on her feet there. Its powers for Sam himself are worth a look: visit the page.

## Before you play

- **Game version:** 1.10.89.0 or 1.0.48.0. On any other version the mod says so and stays off.
- **The same for everyone:** all players need the same game version and the same build of the mod.
- **Turn off DLSS Frame Generation.** It crashed with the mod; DLSS upscaling is fine.
- **Host only for people you trust.** Without a `join_code`, anyone who can reach the host's port can join. A VPN such as Tailscale is the safest way over the internet.

## Install

With the launcher (`WilderTogether.exe`, one file, no installer): it finds the game, installs the newest release and keeps it up to date.
**Settings, Test builds** also gets builds that are still being tested.

By hand: unpack the release's zip and copy `version.dll` next to `DS2.exe`. The first start makes `ds2coop.ini` there. To remove the mod, delete `version.dll`,
`ds2coop.ini` and the `ds2coop-logs` folder.

**Linux and Steam Deck (Proton; one player has joined a session this way):**
1. Install by hand as above, or with the Linux launcher when you have it. The Windows launcher needs Microsoft WebView2, which does not run well under Wine.
2. In Steam, open the game's **Properties** and put this in **Launch options**:
   ```
   WINEDLLOVERRIDES="version=n,b" %command%
   ```
   Without it, Proton loads its own `version.dll` and the mod never starts.
3. Start the game. If the mod does not load, look for a `ds2coop-logs` folder next to `DS2.exe`. If there is none, the DLL was not loaded: check the launch option.

## Play

1. Everybody loads into the world. Press **Delete** in the game for the co-op menu.
2. The host picks Host and presses Connect. If Windows Firewall asks, allow it. For four players set `max_players=4` in the host's `ds2coop.ini` (default 3).
3. A guest picks Join and presses Connect. On the same network the host is found by itself; over the internet type the host's address first (its Tailscale address, or
   its public IP with UDP port 47823 forwarded).

**Over Steam** (first version, not tested between two PCs yet; everybody needs the game from Steam, signed in): the host ticks **Friends can join over Steam**, presses
Connect, then **Invite a Steam friend** or **Copy the Steam code**. The friend accepts, or picks Join and pastes the code as the host's address. No port, no VPN. The code
lets anyone who has it join: to get a new one, empty `steam_code` in `ds2coop.ini` before the game starts.

The menu saves these settings. Characters, the power key, your suit's colour and the party display are under **Settings**. All settings: `ds2coop.ini`, each with a comment.

## Logs and privacy

The mod writes a log of each run into `ds2coop-logs` next to `DS2.exe` (the last 20 are kept), and a dump if the game crashes. The logs hold player names, the addresses
players connect from and what happened in the game. The mod sends them nowhere. They reach the developers only when you press **Send logs** in the launcher.

---

# For developers


## How it fits together

| Piece | Where | What it does |
|---|---|---|
| Mod DLL | `src/mod/` | Named like a system DLL the game imports (`version.dll` by default), so Windows loads it from the game folder. Every export is forwarded to the real system DLL. Does nothing unless `ds2coop.ini` is next to it. |
| Link | `src/net/` | The connection between the players over plain UDP: optional join code, handshake, AES-256-GCM on every packet, keepalive, timeout. Windows CNG only, no third-party crypto. [docs/link-protocol.md](docs/link-protocol.md) |
| Game addresses | `src/mod/game.cpp` | Each address the mod uses is found by byte pattern when the mod starts, never a fixed address. A pattern that's missing turns its feature off and doesn't crash the game. |
| Hooks | `src/mod/hooks.cpp` | MinHook (fetched at configure time, pinned). |
| Link test | `tools/linktest.cpp` | Checks two PCs can reach each other without starting the game. |
| PE tools | `tools/pe_info.py`, `tools/gen_proxy.py` | List the game exe's imports (to pick the proxy DLL) and generate a proxy's export forwarders. |

## Build

Needs Visual Studio 2022 Build Tools (C++ workload) and CMake 3.20+. Configuring fetches MinHook and Dear ImGui from GitHub.

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

There are two editions of the same code. By default you get the developers' one. `-DDS2COOP_PUBLIC=ON` makes the players' one, without the **Debug & testing** tab,
the try-out sliders and the debug keys (`debug_keys=1`). Both play together when made from the same commit.

To change the proxy DLL: `python tools/gen_proxy.py <name>`, then configure with `-DDS2COOP_PROXY=<name>`.

## Try the connection between two PCs (no game needed)

Host:

```powershell
build\Release\ds2coop-linktest.exe host
```

The partner then runs (`--code CODE` only if the host set a `join_code`):

```powershell
build\Release\ds2coop-linktest.exe join <host address>
```

Both sides print a message every second once connected. How the partner reaches the host:

1. **VPN, the easy way:** both install Tailscale, ZeroTier or Radmin VPN and use the host's VPN address.
2. **Same LAN:** the host's LAN address (`ipconfig`).
3. **Port forwarding:** the host forwards UDP 47823 on the router to their PC; the partner uses the host's public IP.

The host's Windows firewall must allow inbound UDP on the port (Windows asks the first time).

### A stand-in partner on one PC

With the game hosting (`role=host` in `ds2coop.ini`), the link test can play the partner on the same PC:

```powershell
build\Release\ds2coop-linktest.exe join 127.0.0.1 --echo
```

`--echo` sends your own poses and animation back 1.5 s later, 2 m to your right. The game lets in only its own
build, so the tool is refused once ("version mismatch") and joins again as the game's build. Add `--lag MS`, `--jitter MS` and
`--loss PERCENT` to fake a bad connection: what the tool sends is held MS more (plus a random 0..jitter, so some
arrive out of order) and PERCENT of it is dropped. For example, `--lag 150 --jitter 60 --loss 5`.
With `--echo`, `--suit N` (0 Suit, 1 Porter, 2 PrivateRoom, 3 SkeletonOnly, 4 Apathetic, 5 Naked, 6 Jacket,
7 NakedTop, 8 DeadbodyBag) and `--camo N` make the copy wear a suit or camouflage you are not wearing. `--wear PERCENT` makes the copy's backpack that worn by
timefall (0 clean, 100 all rust) instead of yours. The game host
side can use a fixed join code with `host --code CODE`.
Without `--echo`, `--boots-swap` makes the stand-in partner wear your boots, then none, switching every 5 s, so boots
changes on the partner's body can be tested without equipping anything.

## Contributing

Fixes, features, tests and bug reports are welcome: [CONTRIBUTING.md](CONTRIBUTING.md).

## License

Copyright (C) 2026 VectorMan896 and contributors.

Wilder Together is free software: you can redistribute it and/or modify it under the terms of the GNU General Public License, version 3
([LICENSE](LICENSE)). It comes with no warranty. The libraries it uses have their own licenses:
[THIRD-PARTY-NOTICES.txt](THIRD-PARTY-NOTICES.txt).
