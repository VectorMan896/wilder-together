<p align="center"><img src="docs/logo.jpeg" alt="Wilder Together" width="200"></p>

<h1 align="center">Wilder Together</h1>

<p align="center">Co-op for DEATH STRANDING 2: ON THE BEACH on PC. Up to four porters in one world.</p>

<p align="center">
  <a href="https://discord.gg/NteAbva3kr"><img alt="Discord" src="https://img.shields.io/badge/dynamic/json?url=https%3A%2F%2Fdiscord.com%2Fapi%2Fv10%2Finvites%2FNteAbva3kr%3Fwith_counts%3Dtrue&query=%24.approximate_presence_count&suffix=%20online&label=discord&logo=discord&logoColor=white&color=5865F2"></a>
  <a href="https://github.com/VectorMan896/wilder-together/releases"><img alt="Newest release" src="https://img.shields.io/github/v/release/VectorMan896/wilder-together?include_prereleases&label=release&color=e0a526"></a>
  <a href="https://github.com/VectorMan896/wilder-together"><img alt="Stars" src="https://img.shields.io/github/stars/VectorMan896/wilder-together?style=flat&label=stars&color=007ec6"></a>
  <a href="LICENSE"><img alt="License: GPL-3.0" src="https://img.shields.io/badge/license-GPL--3.0-2ea44f"></a>
  <br>
  <img alt="Game: DEATH STRANDING 2: ON THE BEACH" src="https://img.shields.io/badge/game-DEATH%20STRANDING%202%3A%20ON%20THE%20BEACH-2b3a4a">
  <img alt="Platform: Windows, Linux" src="https://img.shields.io/badge/platform-Windows%20%C2%B7%20Linux%20(Proton)-2b3a4a">
  <img alt="Status: in testing" src="https://img.shields.io/badge/status-in%20testing-d9534f">
</p>

<p align="center">
  <a href="#install">Download</a> · <a href="#is-it-safe">Is it safe?</a> · <a href="#help-test">Help test</a> · <a href="CONTRIBUTING.md">Contribute</a> · <a href="https://discord.gg/NteAbva3kr">Discord</a>
</p>

Play over Steam, your home network, a VPN such as Tailscale, or direct IP. (`ds2coop` is the mod's code name: the settings file and the logs keep that name.)

**Status (December 2026): a test build. Expect bugs, and use a spare save.** Two and three players have played it together; four is not tested.

> **Your save can be damaged.** Many features are new and were tested by a few people only, mostly with two games on one PC; some not at all. Cargo may vanish or double, a mission may fail
> or get stuck, scenes may not play for everyone, and the game may crash. Story co-op is tested up to the fourth order only. Keep a copy of your save.

Newest published build: `0c35490`, a test build (in the launcher: Settings, Test builds).

This is a fan project. It is not made, approved or supported by Kojima Productions, Sony or any other owner of the game. You need your own copy of the game,
and nothing of the game's files is in here.

## What it does

- **See each other:** body, animations, suit, gear, backpack, cargo, trucks and bikes, with name tags and an outline in each player's colour. Scan a teammate and they glow through walls.
- **One world, the host's:** a guest loads a copy of the host's world, and their own save is not touched. Weather, time of day, connected areas, signs, buildings and the cargo on the floor. Knock out a MULE or put down a floating BT, and it is gone for everyone.
- **Orders together:** a guest can deliver the host's cargo. In the first four story orders everyone has the order's cargo, its markers and the same grade. When a delivery connects an area, the players nearby see the scene too.
- **Drive together:** ride along in a partner's truck (**R**), or take the wheel when they get out. The truck keeps its cargo.
- **The others on your map,** with their markers and routes.
- **Play as Fragile, Tomorrow, Rainy, Higgs and more,** wearing your own gear. On foot, some have a power on **F** (or another key you choose):
  - **Fragile** jumps to where you look, and back again.
  - **Tomorrow** dives into the tar and moves unseen.
  - **Rainy** brings rain that mends cargo cases, hers and those of players beside her.
  - **Tomorrow, Fragile and Higgs** sense BTs from far away, outlined in red.
- **Listen together:** a song one player starts plays for the others who have it switched on (Settings, Music).

**New, little tested:** loading the host's world when the two play on different PCs, joining over Steam, story orders that start for everyone, shared materials for roads and the monorail, going to a partner on the other continent, fast travel together, private lockers, mines, hot springs, caught animals, Watchers and mechs, warnings of slides, floods and fires.

**Still separate in each world:** sandstorms, the floods and fires themselves, most boss fights, and the materials kept in a station.

**Being worked on, not in a published build yet:** one boss for all players, helping a knocked-out partner up, and a partner's climbing rope while they hold it.

What is broken or missing right now is in the [open issues](https://github.com/VectorMan896/wilder-together/issues).

## Credits

**[Sam's Dooms - Teleportation and Tar transport](https://www.nexusmods.com/deathstranding2onthebeach/mods/123) by Osiyossmusic**
([Osi & Yoss Music](https://osiyossmusic.com/)). Wilder Together uses knowledge from it, with the author's kind permission, for Tomorrow's travel under
the ground: what keeps her on her feet there. Its powers for Sam himself are worth a look: visit the page.

## Before you play

- **Game version:** 1.10.89.0 or 1.0.48.0. On any other version the mod says so and stays off.
- **The same for everyone:** all players need the same game version and the same build of the mod.
- **The game's own online features are off while the mod is installed:** no structures, signs or likes from other people's games. Remove `version.dll` to play online again.
- **Turn off DLSS Frame Generation.** With it on, the game can crash as it closes, even without the mod, and that hides the real cause in a report. DLSS upscaling is fine.

## Is it safe?

- **Your saves:** the game saves as usual while you play together, for guests too. Before a session writes to them, the mod copies them to
  `Documents\DEATH STRANDING 2 - ON THE BEACH\ds2coop-backups`: the newest 5, the last of each of 7 days, and the first are kept. A spare save is still the safer choice.
- **Who can join:** host only for people you trust. Without a `join_code`, anyone who can reach the host's port can join. Over the internet, Steam or a VPN such as
  Tailscale is safer than an open port. Never post your Steam code: it lets in anyone who has it.
- **What it does to your PC:** it is one file, `version.dll`, that the game loads from its own folder. Virus scanners can dislike that. The source of every published build is here to read and build yourself.
- **Logs:** each run writes one into `ds2coop\ds2coop-logs` next to `DS2.exe` (the last 20 are kept), and a dump if the game crashes. They hold player names, the addresses players
  connect from and what happened in the game. The mod sends them nowhere: they reach the developers only when you press **Send logs** in the launcher. Do not post them in public.

## Install

**With the launcher:** download it [here](https://github.com/VectorMan896/wilder-together/releases/tag/launcher) (`.exe` for Windows, `.AppImage` for Linux). It finds the game, installs the newest release and keeps it and itself up to date.
The published builds are test builds for now, so switch on **Settings, Test builds**.

**By hand:** unpack the zip of the newest [release](https://github.com/VectorMan896/wilder-together/releases) and copy `version.dll` next to `DS2.exe`. The first start makes the folder `ds2coop` there: settings, logs and
everything else of the mod are in it.

**To remove the mod,** delete `version.dll` and the `ds2coop` folder. The folder also holds what other players built in your world.

**Linux and Steam Deck (Proton; one player has joined a session this way):**
1. Install by hand as above, or with the Linux launcher (`.AppImage`, same link). The Windows launcher needs Microsoft WebView2, which does not run well under Wine.
2. In Steam, open the game's **Properties** and put this in **Launch options**:
   ```
   WINEDLLOVERRIDES="version=n,b" %command%
   ```
   Without it, Proton loads its own `version.dll` and the mod never starts.
3. Start the game. The co-op menu can open as a plain window there instead of inside the game; a fix is on its way. If the mod does not load, look for a `ds2coop` folder
   next to `DS2.exe`. If there is none, the DLL was not loaded: check the launch option.

## Play

1. Everybody loads into the world. Press **Delete** in the game for the co-op menu.
2. The host picks Host and presses Connect. If Windows Firewall asks, allow it. For four players set `max_players=4` in the host's `ds2coop\ds2coop.ini` (default 3).
3. A guest picks Join and presses Connect. On the same network the host is found by itself; over the internet type the host's address first (its Tailscale address, or
   its public IP with UDP port 47823 forwarded).

**Over Steam** (it has worked between PCs in different countries; everybody needs the game from Steam, signed in): the host ticks **Friends can join over Steam**, presses
Connect, then **Invite a Steam friend** or **Copy the Steam code**. The friend accepts, or picks Join and pastes the code as the host's address. No port, no VPN.
To get a new code, empty `steam_code` in `ds2coop.ini` before the game starts.

The menu saves these settings. Characters, the power key, your suit's colour and the party display are under **Settings**. All settings: `ds2coop.ini`, each with a comment.

## Help test

You don't need to write code. Play, and tell us on [Discord](https://discord.gg/NteAbva3kr) or in an [issue](https://github.com/VectorMan896/wilder-together/issues) what you did,
what each player saw, and which build you had. Most wanted: a session with four players, and Linux.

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

Includes code from Stranded Together 2 by TrollTaylor, https://github.com/TrollTaylor/stranded-together-2

Which parts, and what was changed: [THIRD-PARTY-NOTICES.txt](THIRD-PARTY-NOTICES.txt).
