# Link protocol (version 68)

### Optional lost parcel destinations

Type 43 kind 5 uses the same world, round and page framing. Keys are host type-7 per-save handles without the piece index. Value holds the station's 32 bits, excluding 0 and all ones. Level is zero. Only complete tables with unique keys are used. Older decoders reject this kind alone and may log an unknown table. No changes to POST capacity or the protocol version. Use matching builds for testing.

Version 68 (2026-12-28): an anchor's rope carries where it ends and the rest a save keeps (structure events with flag 2: bit 1 of guid[3], two more points).
docs/re/anchor-rope.md. The numbers in between: the comment on `kProtocolVersion` (src/net/link.hpp).

Version 58 (2026-12-26): enemy report (type 14): a camp entry of kind 3 is the BT boss area that is on in the sender's world, always the first entry: uuid
the area's GGUUID, phase how it began (0 BTs caught the player, 1 walked into, 2 a story boss), members 255. And a BT's defeat has its own name in uuid.
docs/re/boss-sync.md section 5, docs/re/bt-sync.md section 4.

Version 57 (2026-12-26): a floor entry (type 7) has a u32 after its order link: the station (construction id) a lost parcel goes to, 0 for any other
piece or when not known. docs/re/cargo-menu.md, "Where the host's lost cargo goes".

Version 56 (2026-12-26): world event (type 22) kind 7, the case a gun is drawn out of: flag 0 built, 1 shown, 2 broken open, 3 cleared away;
GUID byte 0 its size (0..3). docs/re/gun-shots.md, "Gun case break". Kind 8, a worn character's power: flag 0 jumps, 1 has arrived, 2 dives, 3 is
under, 4 comes up, 5 Rainy's rain (GUID byte 0 the weather region, byte 1 the map); its place. docs/re/character-perks.md, "Powers on F".
The game's own stations in the host's list (kind 6) also carry kinds 13 (road section), 25 (monorail section), 17 and 18 (mines).
A mine's GUID byte 2 is the host's level of it. With GUID byte 1 = 1 the event is the mine's fuel instead: state the six amounts ever put in to be mined, GUID bytes 8..11
(i32) the worth used up; flag 0 the host's total, 2 what a guest added. Kind 27 (a mine's shelf, dev edition, only the host): GUID bytes 4..7 the id of its cargo node,
state its number of pieces and a sum of their ids; only logged. docs/re/mines.md.

Version 55 (2026-12-25): structure kinds 15 (chiral bridge: state byte 0 normal or low, f32 at 4 its length) and 20 (transponder: no fields of its own)
are shared. A bridge's type byte may be 2 (80 m).

Version 54 (2026-12-25): a sign's likes, kind 5 events with the sign's own type, area and place and an i32 (1..10000000) in state 0..3. Flag 2: the
host's total, second in the sign's list entry when it has any. Flag 3, guest -> host: what its game just added. docs/re/likes.md, "A sign's likes".
Also: a floor claim's host id, 0 until now for a new drop, is that piece's order link there. A host that has that piece itself refuses the drop.

Version 65 (2026-12-27, docs/re/boss-sync.md section 9): type 34 (the host's boss) is 100 bytes, ten times a second: also the move it does (u32 name hash, u32 count, u32 ms
since it began) and its rotation (f32[9]). The guests' boss does the same. Since 2026-12-29 a dev-edition guest sends the host its own
boss the same way, for the host's retry (section 10); a host of an older build ignores it.

Version 63 (2026-12-27, docs/re/throws.md): a player's grenades and rockets, **type 41**, relayed by the host, each
message sent 3 times and handled once per (player, id). u8 41, u8 what (1 launch, 2 end), u16 id (the sender's message counter), u16 seq
(the throw's number, a launch and its end share it), u16 0. A launch, 112 bytes: u16 weapon, u16 ammo, u16 projectile, u8 level, u8 0,
f64 start x y z, f32 rotation x9, f32 velocity x3, f32 factors x3, f32 a b c (the game's own throwable parameters). An end, 76 bytes: u8 bang
(1 it went off, 0 taken away without one), 7 zero bytes, f64 place x y z, f32 rotation x9. Refused when the projectile is not one that is
shared, the weapon lies and waits (62, 63, 65, 86, 93 to 95), or a value is out of range (net/throws.hpp).

Version 53 (2026-12-25): a building's likes. In its flag 3 event (wear and owner) rotation[4] holds the low 20 bits and rotation[5] the rest, as whole numbers. An
event with flag 3 and GUID byte 8 = 1 stands alone, guest -> host: the likes its game just added, i32 in state 0..3. docs/re/likes.md, "A building's likes".

Version 52 (2026-12-25): a worn part (type 16) can say which hat or glasses it is: flag bit 6, then 5 bytes after the glow: item id u8
(EDSItemId), colour u8 (0..31; 30 gold, 31 silver), turned backwards u8 (hats, 0/1), lens colour u8 (glasses, 0..4), glasses worn with
the hat u8 (0 none). A part whose five bytes make no sense refuses the chunk. docs/re/worn-looks.md.

Version 49 (2026-12-24): an event kind 6, what is paid into one of the game's own postboxes or safehouses. GUID byte 0 the kind (2 safehouse, 3 postbox),
bytes 4..7 the construction id (the same in every game), state the 6 amounts (i32). Flag 0: the host's total, an entry of its list (type 31);
1: it leaves the list; 2: a guest's ask, what it just paid. See docs/re/structures.md, "Paid into the game's own stations".

Version 45 (2026-12-24, docs/re/boss-sync.md step 2): the host's boss fight, **type 34**, host -> guests, not relayed, 52 bytes:
u8 34, u8 flags (1 fight on: BossBattle or InCombatCatcher; 2 a boss is known; 4 BossBattle; 8 InCombatCatcher; 16 AfterBeatBoss),
u16 0, u32 seq, the boss's resource key (16 bytes), u64 its entity id, f32 life, f32 max life, f32 position x y z. Every 250 ms
while the host's fight is on and for 2 s after it ends. The guests only log it next to their own boss (`[boss] the host's fight`).

Version 38 (2026-12-22): structures and signs no longer go as world events (type 22). They are entries of the host's list, type 31, between the
host and one guest, never relayed. All u32 little endian; `events` is a whole type 22 message (one entry's events, as before).

| Byte 1 | Way | Then |
|---|---|---|
| 1 digest | h->g | epoch, version, count, checksum. Every 5 s, and after a change |
| 2 item | h->g | epoch, id, rev, player u8 (who placed it), events |
| 3 index | h->g | the digest's fields, page u8, pages u8, then id and rev per entry (120 a page) |
| 4 want | g->h | epoch, then ids (none: the index), at most every 500 ms |
| 5 ask | g->h | epoch, nonce, seq, op u8 (1 add, 2 change, 3 remove), events. Every 250 ms until confirmed, 8 at a time |
| 6 ack | h->g | nonce, the last seq done |

The epoch is new each time the host's game starts. The host sends a guest at most 4 of these per 50 ms. See src/net/worldlist.hpp.

Also in 37 (2026-12-22, later): a vehicle event's state bytes 8..11 may carry the driver's front steer angle (float, radians) with byte 12
set to 1; a receiver without it ignores them. Bytes 13..16 may carry the driver's steering (truck instance +0xF4, float -1..1) with
byte 17 set to 1 (2026-12-22, build after c6e90ac); also ignored by older receivers.
Since 2026-12-25 (version 51 unchanged, `src/net/truck.hpp`) byte 17 with its top bits 101 means a full truck instead: 13..16 each wheel's turn
(128 = 0, 128 steps per half turn), 17 bit 16 powered, bit 8 headlights, low 3 bits the battery state (0..5, 7 not known), 18..21 each wheel's
height (127 = 0, 127 steps per metre), 22 the steering (127 = 0), 23 the wheels' mean speed (127 = 0, rad/s).
Since version 72 (2026-12-28) byte 12 of a full truck also has its arms' stance (bits 1..2) and how far the cabin is raised (bits 3..7, cm), and the
player who got out of it tells it again (flag 0) when its place or these bytes changed, at most once a second, until somebody drives it.
Since version 98 (2026-12-31) a full truck's steer is an i16 at 8..9 (20000 per radian), 10 is how far the game lifts the truck out of the ground (200 per metre, at most 200),
11 is 0, and 18..21 are the wheels' heights as drawn.
Since version 74 (2026-12-28) byte 22 is the boost (bit 128) and the steering in 7 bits (63 = 0, 63 steps).
While bytes 12 and 17 are 0 (a bike, or a truck whose wheels are not known yet), byte 13 is the kind of vehicle: 1 a truck, 2 a bike (2026-12-29; older builds ignore it).

Version 37 (2026-12-22): the gear message (3): while the Odradek flashlight is on (shown bit 31) and no scan is aimed, flag 64 and
bytes 52-53 carry where it points (a yaw as a scan's) and byte 47 its tilt in degrees (signed); byte 47 stays 0 otherwise.

Version 36 (2026-12-21): world events (type 22) have kind 5, a placed sign: GUID byte 0 its type, bytes 1 and 2 its area (u16), flag 0 placed,
1 removed, with its transform. The gear message's shown bit 31 is the Odradek flashlight. A new ladder is sent when placed, and again at rest.

Version 35 (2026-12-20): a ground entry (type 7) ends with the name of who dropped the piece, as it was at the drop (32 bytes,
zero padded, empty if unknown or your own). 5 entries in a chunk, up to 32 chunks: 160 pieces.

Version 34 (2026-12-20): a placed structure that takes materials (all but ladders and anchors) also sends an event with flag 4: the
6 amounts put into it so far (24 state bytes, i32), and is used once that is in too. With byte 8 = 1 the event stands alone: what a
guest just put in. The host adds it to its total and sends the structure again.

Version 33 (2026-12-20): worn parts (type 16) can hold the character a player wears: a part with flag bit 5 alone, whose GUID
is the character's EntityResource. Parts hidden under it are sent as not visible.

Version 32 (2026-12-20): every placed structure also sends an event with flag 3 (world events, type 22): its wear and the
name of who placed it. A structure is used once all of its events are in. Only the host sends its list on connect.

Type 29 (party, relayed, same-build peers), 64 bytes every 150 ms.
Byte 1 is health percent or 255 for unknown. Byte 2 has down and cinematic
in bits 0 and 1. Byte 3 is zero. Offset 4 is the sequence u32, 8 the
16-byte scene key, 24 a u64 vote ticket or zero, 32 four u64 approval
tickets indexed by player (host only, guests send zero). Little endian.
Stale after 1250 ms. No changes to pose, handshake or saved state.

Version 26 (2026-12-18): the host refuses a guest of another build. OTHER BUILD (packet 6): `[0..3] header
[4..19] the guest's nonce [20..51] the host's build id [52..] HMAC` over the bytes before it, with the join key, as
FULL. The guest logs "version mismatch: the host ... runs build X, this game Y" and stops that attempt (then retries
every 10 s, as after FULL). Types 25 and 26 (a guest's earlier logs and dumps to the host) are gone.

Version 25 (2026-12-17, #85): type 27, the host's saved pick-ups, host -> each guest after it connects, direct (not
relayed). `[0] 27 [1] list (0 ids from the save's permanent list, 1 group ids from its group ring) [2..3] part u16
[4..5] parts u16 (1..64) [6..7] count u16 (1..256)`, then count ids u32 (never 0). Each part is sent 3 times, one part
per 100 ms; the guest merges them (src/net/savedpicks.hpp).

Version 30 (2026-12-20): the gear message's shown bit 23: the sender is in the private room. Sizes unchanged.
Version 24 (2026-12-14): the gear message's shown bits 19..22 carry the Strand's parts. Sizes unchanged.
Version 22: enemy events carry their age.

Version 21 adds floor claim STORE (op 7). The guest reserves a floor mirror
confiscated by a MULE. The host keeps its original hidden, detaches it from
the body and sets bit 7 alongside bit 1 in the owning guest's ground entry.
Bit 7 without bit 1: the piece is on the bed of a truck of the host's, and its position is the truck's (public 12; docs/re/vehicles.md). With bit 3 as well: of a bike, and a load claim for a bike has terminal 1 (test builds only). Floor claim 9 = load:
the guest put a piece it holds on the truck that stands at the claim's position.
A TAKE by that guest switches back to carried. DROP returns the record to the
floor. STORE never means consumption. Packet sizes are unchanged.

Version 20 requires reservations for shared post withdrawals. Type 21 is direct in both directions.
Each 52-byte operation keeps its 16-bit transmission ID. Bytes 24-27 hold the item name for
PUT (2) and a nonzero 32-bit ticket for TAKE (1), RESERVE (3), GRANT (4), CANCEL (5) and
RECEIPT (6). Only the host sends GRANT and RECEIPT. The ticket stays the same on retries.
See [postbox sync](re/posts-sync.md). Earlier protocol versions cannot connect.

Version 23 (2026-12-13): types 25 and 26, a guest's earlier logs and dumps to the host.
Version 16 (2026-12-13): type 24 shared order cargo.
Version 15 (2026-12-12): type 23 map markers; floor claim op 6 wear (a guest's shot or repair spray on a lying piece).
Version 12 (2026-12-11): floor entries and claims carry each piece's saved state (types 7 and 8).

Version 11 (2026-12-11, issue #36): new app message 16, worn parts (relayed); the gear message (3) grows to 60 bytes:
[58..59] the weapon id of the tool in the player's hand (with the shown flag). The [3p] counts cover types 0..31.

Version 10 (2026-12-11, one clock, issue #25): the roster (message 11) gains the host's time of day (2 bytes after
the sequence), so a version 9 guest would refuse every roster. New app message 15, repair (relayed). A version 9 build gets VERSION from a version 10 host.

Version 9 (2026-12-10, porter names): the ground entry's flags gain the piece's owner (who put it down last: bit 4
set, the player 0..3 in bits 5-6), so a version 8 guest would refuse every chunk that names one; new app message 13,
the player's name (relayed by the host). A version 8 build gets VERSION from a version 9 host.

Version 8 (2026-12-10, branch `three-player`): up to 3 guests in a star (the host relays; docs/three-player.md,
"Network"). HELLO and WELCOME carry a 32-byte build id (both sides log the other's); WELCOME carries the guest's slot
(1..3). New packets FULL (4: every guest slot is taken) and VERSION (5: the guest runs another protocol version). New
DATA kind 4, relayed (host to guest: origin byte, then another player's app message). New app message 11, roster.
Every message the host may relay must fit in 1099 bytes (the pose + anim budget is one byte smaller). No join code by
default: the guests simply connect. A version 7 build drops every packet of a version 8 one, but a version 8 host now
answers its HELLO with VERSION and logs it.

Version 7 (2026-12-10): message type 9, world pick-ups (shared_pickups=1; docs/re/world-pickups-spec.md): a chiral crystal or cryptobiote one player picks up vanishes in the other's world. Message type 10, animation pulses (docs/re/partner-actions-spec.md (5)): the one-frame animation requests that start the partner's one-shot actions (picking up, eating, gestures), so their body plays them. A version 6 build drops every packet of a version 7 one.

Version 6 (2026-12-10): message types 7 (the host's ground snapshot) and 8 (the guest's floor claims), for shared floor cargo (shared_floor=1 on both PCs; docs/re/floor-cargo-spec.md). A version 5 build drops every packet of a version 6 one.

Version 5 (2026-12-09): message type 6, the suit's dirt, so the partner's copy gets as dirty (and clean) as they are. A version 4 build drops every packet of a version 5 one.

Version 4 (2026-12-09): the cargo piece flags carry the sender's guns (bit 1: in the hand, bit 2: not shown), so the partner's copy shows them. A version 3 build drops every packet of a version 4 one.

Version 3 (2026-12-09): the gear message grows to 54 bytes with the newest scan's direction (flag bit 6, bytes 52..53, a u16 yaw); the host needs no join code by default. A version 2 build drops every packet of a version 3 one.

Version 2 (2026-12-09): the cargo piece's byte 11 carries flags (bit 0 the delivery glow); a version 1 build drops every packet of a version 2 one, so both PCs need the same build.

UDP, IPv4. All integers little-endian. Code: [src/net/link.cpp](../src/net/link.cpp).

Version 22 changes message type 14. Each of at most 16 defeat records
uses byte 7 for elapsed age in 20 ms units, rounded up (0..250). The other
fields and up to 12 camp entries are unchanged. The sender drops events
aged five seconds and recomputes age on each send. The receiver subtracts
that age from its own monotonic clock at receipt. This includes time waiting
for the game thread but cannot account for unknown one-way network delay.
Reports can change every 100 ms, repeating every 500 ms with fresh defeats
and every two seconds otherwise. The host relays them. Receivers deduplicate
by player and event and require a matching MULE UUID for a knockout.

Message type 13 (2026-12-10, version 9): the player's name (`src/net/name.hpp`), shown to the others as the owner of
a piece on the shared floor. `[0] 13 [1] zero [2] length u8 (1..32) [3] zero`, then the name's bytes (well-formed
UTF-8, no terminator). Names cross a trust boundary into the game's UI text, which reads markup: a name with a control
or invisible character, '<', '>' or '&', or leading or trailing spaces is malformed (the sender sanitizes its own:
`SanitizeName`). Sent every 2 s by every game that has a name (the ini's `player_name`, later the game's online name);
relayed by the host; forgotten when that player leaves.

Message type 12 (2026-12-10, log only): order notices (`src/net/orders.hpp`). A game that starts or completes a mission tells the other players which one (handle, resource ObjectUUID, state) and the number of the host's world it was in (as in the roster; one of another world is not used); each logs its own copy of it (`[orders] player N started ...`). Relayed by the host. A build without it ignores the type.
Since version 39 a story order's finish is shared (#99): what 3 = mine is about to finish and waits, 4 = ready (or not in progress here), 5 = finish it now; handle only, uuid and state zero (a 5 has the finish's arg in `state`: 1 = handed in at a terminal, only for the message shown).
Since version 42 what 6 = the cutscene of the sender's hand-in starts: handle the order, uuid the key of the terminal's sequence network, state the cutscene's node in it. A player near the sender joins it. What 3 with state 1 = handed in at a terminal: its cutscene waits until the others are near, at most 60 s. What 4 with state 1 = the order is not in progress here, do not wait for me.

Version 40 (2026-12-23): floor claim 8 = deliver, and ground result 3 = delivered (req 0, not an answer: the host's game handed in its piece `host id` from this guest's body, so the guest's copy goes; at most 4 a snapshot, each for 5 s).

## Keys

- **Join code:** 20 Crockford base32 characters (100 random bits), shown as `XXXXX-XXXXX-XXXXX-XXXXX`. Typing `I`,
  `L` or `O` reads as `1`, `1`, `0`. The code never goes on the wire.
- **psk** = HMAC-SHA256(key = `"ds2coop/psk/v1"`, message = the 20 normalized characters).
- **No code (the default):** the message is empty, so the psk is public and anyone who can reach the host's
  port can join. The traffic is still encrypted per session (one key pair per guest). A fixed `join_code` in
  ds2coop.ini still works; it must be the same on every PC.
- **Finding the host:** a guest with no address sends its HELLO to the broadcast address of each IPv4 network of its PC
  (from `SIO_GET_INTERFACE_LIST`), to 255.255.255.255 and to 127.0.0.1, all on the host's port, and takes the first
  valid WELCOME as its host. Broadcasts reach a LAN or ZeroTier network, not the internet or Tailscale.
- **Over Steam (2026-12-26):** the same packets, unchanged, as unreliable messages between Steam accounts (`src/mod/steam.cpp`). A guest's host address is then
  `<join code>@<the host's Steam id>`. That code has a psk of its own: it is always needed on Steam, whatever `join_code` says, and does not open the UDP port,
  nor the other way round. A host with `steam=1` listens on both. Steam's way in is off by default.
- **Session:** k = HMAC(psk, `"keys"` | guest nonce | host nonce). The host's sending key is HMAC(k, `"h2g"`), the
  guest's is HMAC(k, `"g2h"`). Both nonces are fresh random 16 bytes per session, so a counter (and so a GCM nonce)
  never repeats under one key.

## Packets

Every packet starts with a 4-byte header: `'D' '2' version type` (version 8).

| Type | Direction | Body | Size |
|---|---|---|---|
| 1 HELLO | guest to host | guest nonce[16], build id[32] (ASCII, zero-padded), HMAC(psk, header \| nonce \| build id) | 84 |
| 2 WELCOME | host to guest | guest nonce[16], host nonce[16], slot u8 (1..3: the guest's), build id[32], HMAC(psk, header \| all before) | 101 |
| 3 DATA | both | counter u64, AES-256-GCM ciphertext, tag[16]. GCM nonce = 4 zero bytes \| counter; aad = header \| counter | 29 to 1129 |
| 4 FULL | host to guest | guest nonce[16], max guests u8, HMAC(psk, header \| nonce \| max) | 53 |
| 5 VERSION | host to guest | the guest's version u8; the header carries the HOST's version. Not authenticated | 5 |

HELLO (1) and VERSION (5) keep their numbers in every later version: a host answers a HELLO of any other version with
VERSION, and a guest of any later version can read it.

The plaintext of a DATA packet is one kind byte, then its body:

| Kind | Body | Meaning |
|---|---|---|
| 0 ping | sender's clock u64 (ms) | sent every second while connected; doubles as keepalive |
| 1 pong | the ping's clock | gives the round trip |
| 2 app | at most 1100 bytes | the sender's own game data (unreliable, unordered) |
| 3 bye | none | the sender is leaving |
| 4 relayed | origin u8 (0..3), then at most 1099 bytes | host to guest only: another player's app message. The origin is the slot of the link the host got it on, never a byte the sender wrote. A guest drops one that names its own slot; the host drops any it receives |

## App messages

The body of an `app` packet starts with a message type byte.

| Type | Size | Body | Sent |
|---|---|---|---|
| 1 pose | 94 | flags u8 (bit 0: the player has a character, bit 1: their game is in a cutscene: the receiver hides their body, bit 3: they sit in a vehicle), player u8 (0 = host, 1..3 = the guest's slot; the host overwrites it with the origin when it relays, and receivers use the link's origin), a zero byte, sequence u32, position 3 x f64, rotation 9 x f32 (columns: right, forward, up), game area u16, then since protocol 70 their place on the vehicle (0 without bit 3): 3 x i16 mm right, forward, up without the cabin's sway, 9 x i16 rotation x 32767 in its axes. Little-endian | by both, about 30 a second (`src/net/pose.hpp`) |
| 2 pose + anim | 94 + block, at most 1099 (relay room) | the pose as above (type byte 2), then an animation block: table size u16, table hash u32 (FNV-1a of the variable names and types), entry count u16, then entries: key u16 (index bits 0-13, type bits 14-15: 0 bool, 1 int, 2 float, 3 vec4) and the value (1, 4, 4 or 16 bytes) | by both while the player has a character (`src/net/anim.hpp`) |
| 3 gear | 48 | flags u8 (bit 0: boots data, bit 1: hood, bit 2: Odradek, bit 3: look, bit 4: lights, bit 5: equipment), hood u8 (bit 0 up, bits 1-7 the hood type; 0 without the hood flag), scans u8 (how many Odradek scans the player has started, wrapping; the receiver plays one scan per change; 0 without the Odradek flag), sequence u32, the worn boots: the 32-byte DSPlayerBootsComponent target block (suit variant, boots type left / right, durability, state, wear), hide bits u8 (bit i: ModelControl slot 7 + i), the suit colour the sender picked u8 (protocol 43: 0 by player number, 1..10 blue, purple, amber, teal, green, red, pink, yellow, lime, white; 5 and up in protocol 58), then the look (0 without its flag): suit u8 (EDSPlayerModelType 0..8), camouflage u8 (0..15), hair colour u8, skeleton look u8, then the suit lights u8 (bits 0-1 the suit strips, bits 2-3 the battery lights: 0 normal, 1 yellow, 2 red, 3 green; 0 without its flag), a zero byte, then the equipment (0 without its flag): exoskeleton item id u8 (0 none), lights u8 (bit 0 exoskeleton, bit 1 mask; bit 2 the mask's face shield is open), exoskeleton wear u8, mask wear u8 (of 255). 52 bytes; 48- and 42-byte messages of earlier builds still decode | by both when it changes (at most every 250 ms) and every second (`src/net/gear.hpp`) |
| 4 cargo | 8 + 18 per piece (at most 60) | zero, sequence u32, count u8, zero; per piece: key u32 (low 32 bits of the sender's record id), name code u32 (the cargo type, from the game's data), slot type u8 (EDSBaggageSlotType), stack u8, level u8, flags u8 (bit 0: the piece glows in the sender's delivery area; bit 1: a gun in the sender's hand; bit 2: a gun the sender's game does not show; other bits zero), case and contents durability u16 (fraction of the item's maximum), amount u16; worn and spare boots are left out | by both when it changes (at most every 250 ms) and every 2 s (`src/net/cargo.hpp`) |
| 5 backpack | 22 + 11 per cell (at most 30), + 60 while taken off | zero, sequence u32, accessories u8 u8 (0..8), colour f32 (0 <= c < 64), rain cover on u8, level u8 (0..2), durability f32 (>= 0), timefall wear u16 (1 - life / maximum, of 65535), cell count u8, taken off u8 (0/1); per non-empty cell: index u8 (0..29), type u8 (1..94), id u32 (not 0, unique), enabled u8, rotation u16, flags u16 (never a cell's position or helper pointer); while taken off, where it stands: position 3 x f64, rotation 9 x f32 | by both when it changes (at most every 250 ms) and every 5 s (`src/net/backpack.hpp`) |
| 6 dirt | 8 + 24 per stain type present (at most 296) | zero, sequence u32, type mask u16 (bit t: stain type t, 0 water, 1 sand, 2 soot, 3 mud, 4 no-kill damage, 5 blood, 6 tar, 7 snow, 8 hand mark, 9 fire, 10 burnt, 11 unnamed; bits 12-15 zero); then for each set bit, ascending: 24 levels u8, one per body sphere (255 x the root of record power / the maximum; until protocol 82 without the root) | by both when it changes by more than 2 (at most every 500 ms) and every 5 s (`src/net/dirt.hpp`) |
| 7 ground | 26 + 13 per result + 171 per entry, one snapshot in 1 to 32 chunks of at most 5 entries (at most 160 pieces) | zero, snapshot sequence u32 (the same in every chunk of one snapshot), chunk u8, chunks u8 (1..32), center 3 x f32 (the guest position the host used), radius f32 (>= 0), result count u8 (0..8, chunk 0 only), entry count u8 (0..5); results: req u32 (the guest's claim number), result u8 (0 ok, 1 refused, 2 stale), host id u64; entries: host id u64 (the host's record id), name code u32, flags u8 (bit 0 mission, bit 1 held by the guest (stashed on the host), bit 2 the guest owns its position, bit 3 made for a guest drop: guest key valid, bit 4 the owner is known: bits 5-6 the player who put it down last (0 the host, 1..3 a guest; zero without bit 4), bit 7 reserved in MULE storage for the holding guest; bit 7 without bit 1: on a truck's bed, and with bit 3 too on a bike's), guest key u32, order link u64, position 3 x f64, rotation 9 x f32 (each within 2), case f32, contents f32, amount f32 (absolute values, as the record holds them), then the saved state (38 bytes: has block u8 (0 or 1), +0x90 u32, +0x94..+0x96 3 x u8, the +0xD0 block's bytes 0..0x1D (all zero without a block)), then 32 bytes of zero-padded sanitized UTF-8 dropper name (zero if absent, omitted attribution for the dropper's own connection, never named when held). Floats finite and within 1e7. The guest applies a snapshot once every chunk of one sequence has arrived; a chunk of an older one is dropped, a newer one starts over | host only, before the cargo message: when it changes (at most every 100 ms) and every second (`src/net/floor.hpp`) |
| 8 floor claims | 8 + 131 per claim (at most 8) | zero, sequence u32, count u8, zero; per claim: op u8 (1 take, 2 drop, 3 settle, 4 new drop, 5 gone, 7 store, 8 deliver (protocol 40: the terminal word names the terminal the guest opened while it holds this host order piece and its own game does not offer it there; the host's game hands in there what that guest's body carries; a piece on the bed of the host's truck or bike: whole orders of what lies on that one too, test builds only), 6 wear (protocol 15: the guest's new case / contents of a lying piece, absolute)), req u32 (random start per connection, then counting up), host id u64 (0 for a new drop), guest key u32 (low 32 bits of the guest's record id), name code u32, position 3 x f64, rotation 9 x f32, case f32, contents f32, amount f32, then the saved state (38 bytes: has block u8 (0 or 1), +0x90 u32, +0x94..+0x96 3 x u8, the +0xD0 block's bytes 0..0x1D (all zero without a block)). Every open claim in each message; the host handles each req once and answers it in the results of its snapshots for 5 s | guest only, before the cargo message: at once when the list changes and every 250 ms while it is not empty (`src/net/floor.hpp`) |
| 9 pick-ups | 8 + 24 per pick-up (at most 40) | zero, sequence u32, count u8, zero; per pick-up: event u32 (random start per connection, +1 each), object id u32 (crc32c of its locator's GUID: the same in both worlds; not 0), type u8 (EDSCollectibleType, below 67), kind u8 (cryptobiote kind 0..4, 5 = not one), zero u16, position 3 x f32. Each pick-up rides in every message for 10 s; the receiver handles each event once and collects the object with the game's own Collect (no item given). At a new connection the pick-ups of the last 10 minutes are sent again | by both: at once after a pick-up, then every 500 ms while any is pending (`src/net/pickups.hpp`) |
| 10 anim pulses | 8 + 8 per pulse (1 to 32; at most 264) | zero, table hash u32 (as in the animation block), count u8 (1..32), zero; per pulse: id u16 (random start per connection, +1 each, wraps), index u16 (the bool variable: bits 0-13, bits 14-15 zero), pose seq u32 (the first pose message sent at or after the pulse). A pulse is a bool that went to 1 and back to 0 between two pose sends (seen by the sender's tick, or by its hook on the game's request flush); one still 1 at the send rides in the animation block instead. Each pulse rides in 4 messages (about 133 ms), the oldest first when more than 32 are pending. The receiver handles each id once (the last 256 remembered), ignores the message if the hash differs from its body's table and a pulse whose index is beyond the table or not a bool there, and sets that variable to 1 on the body for one evaluation of its graph once its playback shows that pose (dropped after 1 s) | by both, right after a pose + anim message, while any pulse is pending (`src/net/pulses.hpp`) |
| 11 roster | 15 + 4 per guest (at most 3) | your slot u8 (1..3), floor guest u8 (the guest the shared floor serves, 0 none), max guests u8, count u8, sequence u32, the host's time of day u16 (hundredths of an hour, 0..2399; 0xFFFF not known; protocol 10, issue #25: guests set their clock to it, `src/mod/clock.hpp`), the host's world u32 (never 0; a new number for every save file it loads and at the title screen: order notices and scores of another one are not used); per connected guest, by slot: slot u8, flags u8 (bit 0: has a character), round trip to the host u16 (ms). The host is not listed (always there). A guest takes its slot from it and who else is here (a guest not listed: its relayed messages are dropped, its mailbox cleared) | host only, to each guest: at once on every change (a guest joins or leaves, the floor guest changes, a character comes or goes) and every 2 s (`src/net/roster.hpp`) |
| 36 mesh switches | 6 + 19 and ceil(N/2) per model, one relay packet | model count u8 (0..24), sequence u32, then per model art GUID (16), root u8 (0/1), controller count N u16 (1..2048), low nibble first (0 skip, 4..7 owned with bit 0 visible and bit 1 shadow, zero padding) | optional, sent and relayed only to peers with the same build ID, with worn updates and independent sequence checks |
| 16 worn parts | 8 + per part 17 to 166; a set in 1 to 8 chunks of at most 1099 (relay room), at most 24 parts | chunk index u8, chunk count u8 (1..8), parts in this chunk u8, set sequence u32 (the same in every chunk of a set); per part: flags u8 (bit 0 visible, bit 1 pinned: on a helper of the player, bit 2 a second helper (customized mover), bit 3 an offset matrix, bit 4 a glove's glow, bit 5 alone the character worn, bit 6 a hat's or glasses' look (version 52); bits 2 and 3 only with bit 1), the resource GUID (16), then only with their flag: helper (16), second helper (16), offset 16 f32 (finite), glow block 48 (the glove component's +0x50..+0x7F), look 5. The parts hang directly on the player: plain Entity, skinned model, no cargo component. The receiver makes each one its copy lacks from the loaded resource with that GUID (none: not shown yet, logged), pins it with the helper and offset, shows it with bit 0, copies the glow | by both, every player: on a change (at most 100 ms apart) and every 1 s, all chunks of the set; relayed by the host; the newest complete set is kept (`src/net/worn.hpp`) |
| 17 weather | 12 + 96 per region; the 64-region table in 6 messages of at most 11 | map u8 (0..3), first region u8, count u8 (1..11), the host's game seconds f32 (finite), zero u32; per region the 0x60-byte entry of the host's DSWeatherManager as is: forecast type u32 (0..14), window start / end f32 (finite, in the host's game seconds), 80 timeline bytes (EDSWeatherStateType 0..11), 4 bytes as is. The guest moves the window into its own game seconds (as far into it as the host was, plus the time since it arrived) and writes the entry into its own manager, while it is on the same map; a host entry older than 10 s is not used | by the host, to every guest, every 2 s; not relayed (`src/net/weather.hpp`) |
| 18 shots | 4 + 184 per shot, at most 5 | count u8 (1..5); per shot: id u16 (the sender's counter), zero u16, bullet record bytes +0x04..+0x07, record bytes +0x70..+0x11F (start f64 x3 at +0x78 with |x| < 1e7, velocity f32 x3 at +0x90 with |v| < 1e5, all finite): the whole record but its pointers (docs/re/gun-shots.md). Protocol 13: the receiver fires it from the shooter's copy | by every player, its own bullets: each rides in 3 consecutive messages, one after each pose packet; relayed by the host; each id handled once (`src/net/shots.hpp`) |
| 19 post | 32 + 32 per piece, at most 33 | one post of the host's: key id u32 + node u64, slot type, carrier, place f32 x3; per piece id u64, name u32, case / contents / amount f32, order link u64 (0: none) | host to one guest, every second for its posts within 300 m; not relayed (`src/net/posts.hpp`) |
| 20 post keys | 4 + 12 per post, at most 80 | the keys of the host's posts near that guest holding anything | host to one guest, every second |
| 21 post ops | 4 + 52 per op, at most 20 | id u16, kind (1 take, 2 put in, 3 reserve, 4 grant, 5 cancel, 6 receipt, 7 made, 8 stow), slot type, key, host record id, name, case / contents / amount, place | guest to host, each op 4 times, handled once |
| 32 network areas | 4 + 6 per area, at most 180 per page | page u8, pages u8, count u8 (1..180); per area: id u32, state u8 (0..2), network level u8 (0..5) | host to guests every 5 s, the whole list; not relayed; a guest connects (upgrade only) what the host has connected (`src/net/qpid.hpp`, docs/re/area-sync.md); version 41 |
| 33 scene steps | 17 + 18 per caller (at most 8, first part only) + 4 per area (at most 5, first part only) + 51 per fact (at most 18), 1 to 8 parts | part u8, parts u8, callers u8, id u32, order handle u64, areas u8; per caller: sequence network key (16), node u16 (below 1024); per area: id u32, connected since the terminal was opened; per fact: kind u8 (1 bool, 2 int, 3 enum), flags u8 (0..7; 4: set while the order finished), context u8 (0..2), key (16), value (16), initial value (16) | by who hands in, with type 12 what 6: what its cutscene goes on to; each part 3 times, a second apart; relayed (`src/net/scenesteps.hpp`, docs/re/party-vote.md); version 44, areas 62 |
| 37 likes | 68 | zero x3, seq u32, likes this session u32, porter levels u8 x5, zero x3, likes u64 x5 (delivery, battle, stealth, service, bridge link; each at most 9999999999), likes received u64 (the total the game shows, at most 99999999999; version 48) | by every player, on change (at most every second) and every 5 s; relayed (`src/net/likes.hpp`) |
| 38 like | 8 | target player u8 (0..3), zero x2, event u32 (random start per run, +1 each). The target adds one like to its own save, once per event, at most 5 a minute from each player | by the giver, three times, 500 ms apart; relayed (`src/net/likes.hpp`) |
| 39 picks | 2 + 9 n | count u8 (0..64), then per piece: order link u64 (its number in bits 52..60), u8 1 when all the order asks for were picked up | by the host to each guest, the whole list every second, also when empty; not relayed (`src/net/picks.hpp`) |
| 53 truck guns | 8 + 16 per weapon, at most 2 | count u8, fitted u8 (the truck's own bits: left side 0..3, right side 4..7, each 0..6), zero, sequence u32; per weapon: side u8 (0 left, 1 right), kind u8 (1..6: 5 machine gun, 6 cargo hook), state u8 (0 folded, 1 idle, 2 fires, 3 hook out, 4 pulls in), aims u8 (0/1), place it points at f32 x3, from the truck along its axes (within 2000; zero when it aims at nothing). By who drives a truck, on a change and every 100 ms, every second without a weapon; relayed (`src/net/truckguns.hpp`). Its bullets go as type 18, gun 0x76 or 0x77. Told and shown by test builds only |
| 52 special weapons | 68, 8 or 24 | what u8, id u16; 1 a bola: gun u16, zero u16, place f64 x3, rotation f32 x9; 2 a maser's beam: gun u16, firing u8, zero; 3 a MULE downed: attack u16, defeat type u8, zero, uuid (16). A beam every 100 ms while it is on, the others three times; each id once; relayed (`src/net/specials.hpp`) |
| 54 hit | 104 | flags u8 (the game's seven, bit 7 zero), id u16 (the sender's counter; shown once), GUID of the material that hit (16), GUID of the material that was hit (16), context u32 (the game's third key), place from the player's place f32 x3 (within 4 m), axes f32 x9 (rows), way it came along f32 x3 (within 5000), strength f32 (0..10). The blood or sparks a hit drew on the sender, three times each, for show only; relayed (`src/net/hits.hpp`). Told and shown by test builds only |
| 49 creatures | 8 + 84 per creature, at most 8 | count u8, zero u16, sequence u32; per creature: id u16 (new for each), kind u8 (1 rat, 2 spider), state u8 (3..8), size f32, the GUID of the helper it hangs on (16, zero: the player's own place), place there f32 x3, rotation f32 x9, and where that is from the player, along their axes, f32 x3 (zero: not known). The chiral creatures on the sender, the whole list on a change and every 200 ms, and for 2 s after the last; relayed (`src/net/creatures.hpp`) |
| 48 Watchers | 12 + 32 per Watcher alive, at most 16, + 24 per dead one, at most 8 | alive u8, died u8, zero, area u16, zero u16, sequence u32; per Watcher alive: the entity's GUID (16), kind u8 (1 floating, 2 hunter), life u8 (percent, 255 unknown), seconds seen u16, place f32 x3; per dead one: GUID (16), kind u8, zero x3, event u32. By every game twice a second, those within 200 m and those that died in the last 30 s; relayed (`src/net/watchers.hpp`) |
| 55 truck driver | 60 or 16 | what u8, then: 1 what a guest says while it sits in a truck or on a bike and for a second after, every 250 ms: state u8 (0 in none, 1 at the wheel, 2 gave way), whose u8 (0 of its own copy of the world, 1 to 4 one only shown there for player 0 to 3: then the number is 0), world u32, sequence u32, the truck's number u64 (0 in none; bits 41 to 55 zero), its kind (16), where it stood before anybody drove it f64 x3; 2 the host's word, to every guest every 250 ms while a guest says something: zero u16, world u32, sequence u32, per player u8 who drives the truck that player is in (0..3, 255 not decided). Not relayed (`src/net/wheel.hpp`). Told and used by test builds only |
| 56 sticky hooks | 8 + 68 per hook, at most 3 | count u8, zero u16, sequence u32; per hook: from u8 (0 the hand, 1 the truck's left side, 2 its right; each once), zero u8, the gun's weapon id u16 (not 0), zero u32, place f64 x3 (within 1000000), rotation f32 x9 (rows of length 1). The hooks of the sender's sticky guns that are out, every 50 ms, and for half a second that none is out; without news for a second it is gone; for show only; relayed (`src/net/hookline.hpp`). Told and shown by test builds only |
| 50 station stock | 64, or 16 + 28 per station, at most 32, or 16 + 44 per box, at most 24 | what u8, then: 1 an order, guest to host, every 300 ms until answered: zero u16, world u32, serial u32, station u32, taken u32 x6, given u32 x6; 2 its answer, host to that guest: granted u8, zero, world, serial, station, the host's amounts before u32 x6 and after u32 x6; 3 the host's stocks, every second: count u8, zero, world u32, sequence u32, the last serial answered to this guest u32, per station id u32 and amounts u32 x6; 4 the same of the Post Boxes and safehouses players built, at most 24 of 44 each: the host's id u32, kind u32 (2 or 3), place f32 x3, amounts u32 x6; an order names one by the host's id. Not relayed (`src/net/stock.hpp`) |
| 45 holograms | 8 + 54 per hologram, at most 8 | count u8, area u16, sequence u32; per hologram: id u16 (new for each projection), projectile u16, age u32 ms, its resource's GUID (16), place f32 x3, rotation i16 x9 (of 32767). What the sender's own thrown devices project, the whole list every 100 ms and for 2 s after the last ended; relayed (`src/net/decoys.hpp`) |
| 44 cargo on its way | 12 + 64 per moment, at most 5 | moments u8, ended u8, zero, host record id u64; per moment: ms u32, position f64 x3, rotation f32 x9. By the host to its guests every 60 ms while a piece it let go moves, at most 8 pieces; not relayed (`src/net/flight.hpp`) |
| 43 world tables | 10 + 13 per row, at most 83 | kind u8 (1 orders, 2 facilities, 3 corpus, 4 roads and monorails), page u8, pages u8, rows u8, round u8, world number u32; per row: key u64 (order handle or facility number), value i32 (orders: 1 in progress, 2 done; facilities: points; corpus: key number / 32 + 1, value 32 entries as bits; roads: condition 0..10000), level u8 (0..5, else 0). By the host to its guests, all whole tables every 5 s; not relayed; used only by a guest who stands in the host's world (`src/net/worldtable.hpp`) |
| 42 world copy | ask 2; part 12 + up to 1088; got 40 | kind u8. 1 ask. 2 part: id u32, size of the whole block u32 (at most 20 MB), index u16, bytes. 3 got: id u32, next u16 (all before it arrived), 32 bytes = a bit for each of the 256 parts from `next` on. The block: "WTW1", world number u32, size u32, the save compressed (XPRESS Huffman), its MD5 checked (`src/net/bulk.hpp`, `worldcopy.hpp`) | ask: a guest who visits, every second until it comes; parts: the host to that guest, a window that grows and halves on loss; got: that guest; never relayed |
| 35 score | 100 + 36 per likes row, at most 27 | rows u8, grade u8 (0..15), damage u8 (0..100), event u32, order handle u64, order uuid (16; zero: only in that save), likes u32 x5 (each at most 1000000, before the difficulty), facility id u32, points f32 (0..1e6), pieces u16, carrier u8 (0..3; lost cargo a guest carried and the host handed in: that guest, who alone adds it; protocol 51), ranks u8 (0..6), the record's bytes +0x30..+0x3F, 6 pairs kind u8 and rank u8 (0..4) of the page's lines (protocol 62), connection u32 (what the finish added to the facility's own points, 0..1000000), world u32 (as in the roster); per row: likes i32, category i32 (0..15), count i32, flags u32, number i32, rule uuid (16) | by every player for each order its game finishes; each 3 times, a second apart, handled once; relayed (`src/net/score.hpp`, docs/re/party-vote.md); version 45 |
| 30 MULE positions | 8 + 32 per MULE, at most 33 | count u8, zero u16, sequence u32; per MULE: locator uuid[16], place f32 x3, heading i16 (1/10000 rad), distance from the sender u16 (dm) | every game, 10 times a second (5 before version 31), for the MULEs it runs; relayed (`src/net/mules.hpp`) |
| 22 world events | 4 + 104 per event, at most 10 | id u16, kind (1 quake, 2 far quake, 3 structure, 4 vehicle, 5 sign, 6 a station of the game, 7 a gun case, 8 a power, 9 a guest's corpus entry or repair for the host, 10 a wild animal: flag 0 seen, 1 caught, docs/re/animals.md, 15 a swarm of chiral creatures near the sender, test tools only: content id u64, kind u32, number u16, map u16, docs/re/chiral-creatures.md), flag, 16 bytes (the quake resource GUID; a structure: kind byte, level byte, the sender's construction id at 4..7, flag 1 = removed, flag 2 = 5 points of an anchor's rope, flag 3 = its wear (first rotation f32) and its owner's name (length in byte 11, then the 24 bytes and 3 bytes in each of the next three rotation f32s), flag 4 = its materials, 6 i32 in the 24 bytes (byte 8: 0 the total, 1 just added by a guest); a vehicle: its resource streaming key), position f64 x3, rotation f32 x9, 24 bytes of a structure's own fields (src/net/structures.hpp; a vehicle, since version 31: the sender's clock in ms, f64, in the first 8) | everyone, relayed by the host; quakes and structures 4 times, vehicle updates once (30 a second while riding; 10 before version 31); handled once per (player, id) |
| 23 map markers | 8 + 16 per point, at most 40 | zero, sequence u32, count u8 (0..40), zero; per point: set u8 (0..4), point u8 (0..19), kind u8 (the point's number, 0 a bend of a route), zero, position f32 x3 (finite, within 1e6). The sender's player map markers on their own continent; it replaces the previous list; empty = all cleared, or loading. The receiver shows them as icons and lines only, never as markers of its game (docs/re/map-markers.md) | every player, its own markers: on change (at most 500 ms apart) and every 5 s; relayed by the host (`src/net/markers.hpp`) |
| 24 shared order cargo | 8 + 24 per piece, at most 32 | zero, sequence u32, count u8 (0..32), zero; per piece: the order's handle u64, piece index u16 (0..511), place u8 (1 carried, 2 put down, 3 handed in), slot type u8 (carried only), then 12 bytes: put down the position f32 x3 (finite, within 1e6), handed in the terminal id u32 and 8 zero bytes, carried all zero. The sender's whole list of the shared orders' pieces it has, put down or handed in (the last kept 30 s); it replaces the previous one. Only with `order_cargo=1` (`src/mod/sharedcargo.cpp`) | every player: on change (at most 250 ms apart) and every 2 s; relayed by the host (`src/net/ordercargo.hpp`) |
| 25 log chunk | 19 + name (1..64) + data (1..960) | zero, file id u32 (FNV-1a of the name), offset u32, total u32 (compressed size, at most 64 MB), raw u32 (size before compression, at most 512 MB), name length u8, the file name (letters, digits, `-`, `_`, `.`), the data. A guest's earlier run log or crash/hang dump of the last 24 h, compressed (Windows XPRESS_HUFF), one file at a time; the host saves it in `ds2coop-logs\partners` as `guestN-<name>-<file>` (`src/mod/logsend.cpp`) | a guest after it connects, at most 6 chunks every 50 ms and 24 unacknowledged; from the last acknowledged byte again after 400 ms without progress; never relayed (`src/net/logs.hpp`) |
| 26 log ack | 10 | zero, file id u32, next u32: the bytes of that file the host has, from the start | the host, for each chunk; never relayed |
| 15 repair | 8 + 8 per piece (1..16) | target player u8 (0..3), count u8, zero u8, event u32; per piece: key u32 (the cargo message's), case u16 (of 65535), zero u16. The sender's repair spray mended those pieces on the target's copy (issue #28); only the target applies it, raising its own records' case to that level (never lowering) | every player, to every peer, 3 times 500 ms apart; relayed by the host; each (sender, event) handled once (`src/net/repair.hpp`) |

Relayed by the host (kind 4) to the other guests: types 1, 2, 3, 4, 5, 6, 9, 10, 12, 13, 14 (and 15, 16, 18, 22, 23). Never relayed: 7 ground and
8 floor claims (between the host and each guest on its own) and 11 roster. Each receiver keeps sequence numbers, pick-up events
and pulse ids per origin.

Positions are Decima world coordinates: metres, Z up. The receiver drops a pose older than the newest it has
(sequence numbers wrap; compared as a signed difference) and a malformed one (wrong size, a value that is not finite,
a position beyond 10,000 km, a rotation entry beyond 2). The game does not show poses as they arrive (about 30 a
second, unevenly, while it draws 60-140 frames): it plays them back about 3 poses (100 ms) behind the newest,
interpolated every frame, at the sender's pace, slightly faster or slower to keep that distance
(`src/net/interp.hpp`). Each pose's animation variables are applied with it.

The animation block carries the player's animation-graph inputs (the AnimationManager variables, the same table on
both PCs): each change is repeated in the next 3 blocks, and every block also refreshes 32 unchanged entries in turn,
so a lost packet heals within about 0.6 s. The receiver applies entries in arrival order on top of what it has, and
ignores a block whose table size or hash differs from its own (another game version). A block is malformed if it is
short or has trailing bytes, an index beyond the table, or a float that is not finite or beyond 1e6.

## Rules

- **Guest:** sends HELLO every 500 ms with the same nonce until a WELCOME that echoes its nonce arrives, then derives
  the keys and is connected. It sends a ping at once. It gives up after 15 s.
- **Host:** answers a HELLO with a valid MAC with WELCOME. It is connected when the first DATA from that guest decrypts.
  A wrong code gets no answer, so a guest can't tell a wrong code from a wrong address.
- **Replays:** a HELLO whose nonce the host saw recently is ignored. DATA counters go through a 64-packet replay
  window, and DATA from any address other than the partner's is dropped.
- **More guests:** a HELLO from a new address takes the lowest free slot 1..max guests (`max_players` - 1 in the
  host's ds2coop.ini, default 2); with none free the host answers FULL (logged on both sides, at most once per 10 s
  per address on the host) and the guest stops that attempt. A HELLO with a new nonce from a connected guest's own
  address restarts that guest's session in the same slot (its game restarted). Each guest has its own keys, counters,
  replay window, timers and round trip.
- **Other versions:** a HELLO of another protocol version gets VERSION and a "version mismatch" log line on the host;
  the guest logs "version mismatch" and keeps trying (an unauthenticated answer must not end it), giving up after 15 s
  with that reason.
- **Other builds:** a HELLO of this protocol with another build id gets OTHER BUILD (authenticated) and a "version
  mismatch" line on the host naming both builds, before any slot is given (so also when the host is full).
- **Rate limit:** the host checks at most 20 HELLOs per second, which bounds the work a flood can cause.
- **Timeout:** no valid packet for 10 s ends that guest's session; the others stay. The guest's link stops; the mod's
  session then tries again every 3 s (every 10 s after FULL or VERSION) with a new nonce, to the same address or by
  the LAN search, until the player disconnects.

## Known gaps

- No reliable channel yet (needed for saves and events).
- IPv4 only.
- One spoofed-source case: an attacker who can fake the partner's IP address and replay an old HELLO from more than 16
  sessions ago could restart the session. It would need the code to do anything more.
- The forwarders in the proxy DLL name `C:\WINDOWS\System32` as it was on the build PC.

## Mission pickup recovery (#63)

For a linked mission TAKE, the terminal word carries a nonzero 31-bit pickup
ticket. Bit 31 requests restoration of that transfer. Zero retains ordinary
TAKE behavior. GONE still uses the terminal ID. The host advertises the ticket
in the mission ground entry's guest_key and echoes it to the holder on grant.
The TAKE guest_key remains the low word of the local record ID. Tickets
correlate records and provide no authentication. Packet sizes are unchanged.
Both peers must support this extension for restart recovery.

Version 24 (2026-12-14): the gear message's shown bits (`src/net/gear.hpp`, `equip_shown`) carry the sender's Strand
parts: bits 19..21 = which of its Strand's three parts show (in the hand, aimed, stretched), bit 22 = known (the
Strand is in the hand). A version-23 decoder refuses those bits, so every player needs version 24.

Private protocol 92 scopes type 24 to a world (u32 at +8). Protocol 93 adds six 16-byte bounded numeric result strings to type 35. All players must match.
