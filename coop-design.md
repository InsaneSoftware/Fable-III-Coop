# Fable 3 co-op on our own server: research and design

Written 2026-12-23. Game: Steam Fable 3 v1.1.1.3, GfWL title id `4D53090A`.
Sources: disassembly of `Fable3.exe` (read-only) and real runs with our `xlive.dll`.

Every statement is marked:
- **[RUN]** seen in `logs\xlive.log` during a real run with `F3L_LIVE=1`
- **[ASM]** read from the disassembly only, not yet seen happening
- **[GUESS]** an assumption that still needs proof

## 1. How co-op works in the game

The exe still contains its debug strings, so class and function names below are the
game's own.

### 1.1 Three layers

| Layer | Game class / file | What it does | xlive functions |
|---|---|---|---|
| Transport | XRNM ("XRN_*" strings, statically linked) | Reliable + unreliable channels over one UDP socket. "Links" between two players, with a link request that carries a first message | 3, 4, 6, 11, 16, 21, 25, 27, 53, 65, 66 |
| Presence ("orbs") | `CLivePresence` (`NLivePresence.cpp`) | Each player hosts a tiny matchmaking session that advertises region and position. Players in the same region find each other, open links, and appear as orbs. Orb gifts, "join my game" requests, stats and gamer pictures travel over these links | 5300 (through `CNetLiveManager`), 5312, 5256, 5320, 5321, 55, 56, 57, 63, 64, 73, 5264, 5339, 5282, 5273 |
| Co-op game session | `CNetSessionManager` (`NetSessionManager.cpp`), `CNetLiveManager`, `CNetOldSystem` | The session the two players actually play in. Uses the same link transport | 5300, 5322, 5318, 5327, 5326, 5325, 5336, 5332, 5330, 69, 5315, 5208, 5317, 5329 |

There is one `CNetLiveManager` object (at `0x1DBE470`). Presence and co-op both create
their session through it. If a session already exists, `CreateSession` calls
`XSessionModify(handle, newFlags, 1, 1)` instead of creating a second one. [ASM]

### 1.2 Socket and transport

- One socket: `XSocketCreate(AF_INET, SOCK_DGRAM, 254)`, bound to `0.0.0.0:1000`, set
  non-blocking, then an overlapped `XWSARecvFrom` with a 1264-byte buffer and an event
  (no completion routine). Results are collected with `XWSAGetOverlappedResult`. [RUN]
- Protocol 254 is VDP. On Xbox, VDP adds a 2-byte length prefix for voice. Our DLL opens
  plain UDP; both ends run our DLL, so framing stays consistent. [RUN for the socket,
  GUESS that no code depends on VDP framing]
- Every peer is addressed as `IN_ADDR` + port **1000** (`htons(1000)` is hard-coded in
  `ConnectToFriend` and `ConnectToPeers`). [ASM]
- Before a link is opened XRNM calls `XNetConnect(ina)` and then polls
  `XNetGetConnectStatus(ina)` until it is `CONNECTED` (2). [ASM]
- `XNetStartup` parameters seen: size 13, flags `0x02`, recv/send buffer 32 K, 255 keys,
  255 security associations. `XNET_STARTUP_BYPASS_SECURITY` is not set. [RUN]

### 1.3 Presence session (seen at the main menu)

In LIVE mode the game creates this without any player action, about 100 s after start
(when the main menu is up). Not created in local mode. [RUN]

```
XUserCheckPrivilege(0, 254 MULTIPLAYER_SESSIONS)      must return allowed
XUserSetContext(0, 0x800A GAME_TYPE, 1)   XUserSetContext(0, 0x800B GAME_MODE, 0)
XNetRandom(1 byte)                                    picks the search bucket
XSessionCreate(flags 0x32F, user 0, public 1, private 1, &nonce, &info, ov, &handle)
    flags = HOST | PRESENCE | STATS | MATCHMAKING | PEER_NETWORK
            | INVITES_DISABLED | JOIN_VIA_PRESENCE_DISABLED
    info is zero on entry; the game expects XNKID, XNKEY and host XNADDR filled in
XUserSetProperty x9 (table below)
XSessionJoinLocal(handle, 1 user [0], private slot [1])
```

`CreateSession` only goes ahead when `XUserGetSigninState == 2` (signed in to LIVE) and
privilege 254 is granted. [ASM, consistent with RUN]

Properties the host advertises (ids are the game's own, names are mine):

| Id | Type | Value at main menu [RUN] | Meaning |
|---|---|---|---|
| `1000000A` | int32 | 0 | region id (`m_region`) [ASM] |
| `5000000B` | float | 1.0 | position X in region [ASM] |
| `5000000C` | float | 1.0 | position Y in region [ASM] |
| `20000011` | int64 | own xuid | host xuid; searched for by friends [ASM] |
| `10000012` | int32 | 0 | bucket = random byte mod bucket count [ASM] |
| `10000018` | int32 | 0 | unknown flag; searches ask for 1 |
| `10000019` | int32 | 0 | unknown flag; searches ask for 0 |
| `1000001B` | int32 | 0 | unknown |
| `1000001D` | int32 | 0 | unknown, only non-zero when co-op is allowed [ASM] |

Presence state machine (`m_internalState`): NONE -> CREATING -> STARTING ->
FRIENDFINDING -> SEARCHING -> CONNECTED -> PICTURE_LOADING, plus ERROR. It only runs past
session creation once the player is in the world (`m_region != 0`). [ASM]

### 1.4 Finding other players [ASM]

**Friends** (`FindFriends`, `ConnectToFriend`):
1. `XFriendsCreateEnumerator(user, 0, 100, &cb, &h)` then `XEnumerate`. Each item is an
   `XONLINE_FRIEND` (196 bytes). This call was also seen in the real run, at the main
   menu. [RUN]
2. A friend is used when `dwTitleID == 0x4D53090A` and `dwFriendState` has bit `0x01`
   (online) and bit `0x10` (joinable). Friends who fail the test are skipped.
3. `XSessionSearchByID(friend.sessionID, user, ...)` must return one
   `XSESSION_SEARCHRESULT` holding that friend's `XSESSION_INFO`.
   (A second path uses `XSessionSearch` procedure **3**, 1 result, 1 property
   `20000011 = friend xuid`.)
4. `OpenConnection`: `XNetRegisterKey(&info.sessionID, &info.keyExchangeKey)`, then
   `XNetXnAddrToInAddr(&info.hostAddress, &info.sessionID, &ina)`. `ina` must not be 0.
5. Open an XRNM link to `ina:1000` with the "initial message" as link request data.

**Strangers in the same region** (`FindSessions`, `ConnectToPeers`):
1. `XSessionSearch(procedure 1, user, 50 results, 7 properties, 2 contexts, ...)`,
   called first with no buffer to get the size (expects `ERROR_INSUFFICIENT_BUFFER`),
   then with a buffer and an overlapped structure.
   Properties: `1000000A` = my region, `5000000F` = -FLT_MAX, `5000000D` = +FLT_MAX,
   `50000010` = -FLT_MAX, `5000000E` = +FLT_MAX (a bounding box that is fully open),
   `10000012` = bucket (increases by one per search), `10000018` = 1, `10000019` = 0.
   Contexts: `800A` = 1, `800B` = 0.
2. For every result (stride 92 bytes): reads property `20000011` from the result's own
   property list (so results must carry properties), calls
   `XNetXnAddrToMachineId(&result.info.hostAddress)` and skips the result if the machine
   id equals its own. Then the same `OpenConnection` + link as for friends.

**Incoming link** (`OnLinkRequest`, `ProcessInitialMessage`): accepted only if the first
data is an initial message. Rejected if the xuid equals the local one or if the region
differs. `XUserAreUsersFriends` decides the "is friend" flag.

Messages on a presence link (names from the game): Initial, UpdateRegion, OrbDonation,
ReceivedOrbDonation, **OrbJoinRequest**, StillAliveRequest, StillAlive, StatsRequest,
Stats, ReRequest. These are game data; our server never needs to read them.

### 1.5 Starting a co-op game [ASM]

Three ways in, all ending in the same join:

- **Orb**: Lua `JoinGameViaOrb` / `CanJoinGameViaOrb` -> `SendOrbJoinRequestMessage`
  over the existing presence link. No xlive call is involved in the request itself.
- **Invite**: `XShowGameInviteUI(user, NULL, 0, NULL)`; the GfWL guide picks the friend.
  The receiver gets notification `XN_LIVE_INVITE_ACCEPTED` (`0x02000002`, parameter =
  user index), calls `XInviteGetAcceptedInfo(user, &info)`, checks
  `info.dwTitleID == 0x4D53090A`, shows its own confirmation box, then joins
  `info.hostInfo`.
- **Matchmaking** (`CNetMatchmakingSystem`, Lua `JoinCoop` / `JoinPvP`):
  `XSessionSearchEx` with a procedure index, properties and contexts supplied at run
  time. Not decoded yet; it is not needed for two friends.

The host side (`CNetSessionManager::CreateSession`): flags = existing flags
`| HOST | PRESENCE`, and `INVITES_DISABLED` is set or cleared by a game check. Because the
presence session already exists this becomes `XSessionModify`. Then `XNetQosListen`
(flags `SET_DATA|ENABLE`, or `SET_DATA|SET_BITSPERSEC|ENABLE`), `XSessionJoinLocal`,
`XSessionJoinRemote` when the partner arrives, `XSessionStart`.

The joiner: `XSessionCreate(flags, user, 1, 1, &nonce, &info, ov, &handle)` with `info`
already filled in from the invite or search result (no HOST flag), `XSessionJoinLocal`,
then a link to the host ("CNetOldSystem::OnLinkOpened ... received co-op link handle").

Ending: `XSessionLeaveRemote`, `XSessionEnd`, `XSessionDelete`, `XNetQosListen(RELEASE)`,
`XNetUnregisterInAddr`, `XNetUnregisterKey`.

### 1.6 Notifications the game waits for [ASM]

The listener created right after `XPresenceInitialize(100)` handles:

| Id | Name | Game reaction |
|---|---|---|
| `02000001` | `XN_LIVE_CONNECTIONCHANGED` | parameter `0x001510F0` (connection established) sets the "online" flag; any other value means disconnected and tears co-op down |
| `02000002` | `XN_LIVE_INVITE_ACCEPTED` | reads the invite and joins (1.5) |
| `02000003` | `XN_LIVE_LINK_STATE_CHANGED` | parameter 0 means cable unplugged |

Our DLL currently sends only `XN_SYS_SIGNINCHANGED`. It never sends
`XN_LIVE_CONNECTIONCHANGED`, so that "online" flag stays off. The presence session is
created anyway [RUN], but invites or co-op may be blocked by it. **First DLL change to
make**: in LIVE mode queue `XN_LIVE_CONNECTIONCHANGED(0x001510F0)` for every listener
that subscribes to the LIVE area.

### 1.7 Online storage in LIVE mode [RUN]

Only in LIVE mode, 27 s after start:
```
XStorageBuildServerPath(user 0, facility 2 PER_TITLE, item "*")          -> XStorageEnumerate(max 20)
XStorageBuildServerPath(user 0, facility 3 PER_USER_TITLE, "items.dat")  -> XStorageDownloadToMemory(4096)
XStorageBuildServerPath(user 0, facility 3 PER_USER_TITLE, "cnpc.dat")   -> XStorageDownloadToMemory(4096)
```
We answer "empty" and "file not found" and the game carries on. Other item names in the
exe: `Divorce.dat`, `butlerschoice`, `ddlcnames`, `LiveDate`, `Presence`. These are
gifts and messages left for offline players; optional for co-op.

### 1.8 Second real run: in the world and in the Sanctuary co-op room [RUN]

Capture: `logs\captures\2026-12-23_2320_live_sanctuary.log` (LIVE mode, save loaded, Dweller
Camp, Options menu, Sanctuary LIVE room, every option in that room used, normal exit).

On loading the save (4 s after the presence session was created):
```
XSessionModify(h, 0x12F, 1, 1)      JOIN_VIA_PRESENCE_DISABLED cleared
XSessionStart(h, 0)
XNetQosListen(XNKID 00000000 00000000, data = L"My Game" (14 bytes), 0, ENABLE|SET_DATA)
XFriendsCreateEnumerator(0, 0, 100) + XEnumerate
XSessionModify(h, 0x02F, 1, 1)      INVITES_DISABLED cleared: session is now joinable and invitable
XUserReadStats(views C9 and CA)     XSessionWriteStats(view CA, 12 int64 stats)  XSessionFlushStats
```
- The QoS listener is started with an all-zero XNKID. The co-op session manager never
  received the session id because `CNetLiveManager` owns it. Harmless for us; QoS can stay a stub.
- Each time the player enters a new area: `XNetRandom(1)`, `XUserSetProperty` for position
  (`5000000B`, `5000000C`), and the friends list is read again.
- Property `1000000A` (region) stayed **0** the whole time and **no `XSessionSearch` was
  ever made**, also not in the world. This matches the `m_region == 0` branch in the state
  machine. Why the region stays 0 is not known yet. Candidates: the "online" flag that
  needs `XN_LIVE_CONNECTIONCHANGED`, the live-presence mode setting of the save, or the
  orb feature not being unlocked this early in the story.
- No packet was sent or received in the whole session.
- Options menu entry "LIVE" calls `XShowGuideUI(0)`.
- **The LIVE room in the Sanctuary calls `XShowFriendsUI(0)` for its partner options and
  nothing else** (plus `XUserReadGamerPicture` for the own picture). No
  `XShowGameInviteUI`, no search. On PC, choosing a co-op partner is done entirely inside
  the GfWL friends window; the game then only waits for `XN_LIVE_INVITE_ACCEPTED`.
- Privilege 254 is checked repeatedly while in the Sanctuary.
- Entering the Sanctuary options reads profile setting `10040002` 120 times in one
  second; we have no value for it and report the default. No visible problem.

Third run (`logs\captures\2026-12-23_2345_live_connchanged.log`), with the DLL now sending
`XN_LIVE_CONNECTIONCHANGED(0x001510F0)`: the game takes the notification on all five LIVE
listeners without problems and start-up is unchanged. Four minutes in, the region
property was set for the first time: `1000000A = 0xB0ED7AAA` (a hash, not a small number),
followed by a position update and a friends read. No `XSessionSearch` followed in the 30 s
before the game was closed. The user confirmed they had walked into a new area and saved
this time, so the region is set on an area change, not by the notification; the effect of
the notification itself is still unproven (it does no harm).

Why no search [ASM]: `FindSessions` only searches for strangers when the live presence
mode (`m_livePresenceMode`, object offset 0x25C, set through `SetLivePresenceMode`) is
**2**. In any other mode it goes straight to CONNECTED and only the friends path runs
(friends list -> `XSessionSearchByID` per joinable friend). With an empty friends list
nothing happens, which is exactly what all three runs show. The mode is the in-game orb
visibility option (Lua `ShowInfoBoxWithCurrentOrbVisibilityOptions`). For two friends the
friends path is all we need, so milestone 1 should feed the friends list rather than the
region search.

Consequence for the design: **`XShowFriendsUI` is the entry point for co-op on PC.** Our
replacement must show our own friends list (who is online, "join" and "invite" buttons).
"Join" and an accepted invite both end the same way: the DLL stores an `XINVITE_INFO`
with the host's `XSESSION_INFO` and queues `XN_LIVE_INVITE_ACCEPTED`.

## 2. What `XNADDR`, `XNKID`, `XNKEY` and `IN_ADDR` must be

- `XNKID` (8 bytes): session id. The game only stores, compares and passes it back. It
  logs it as a 64-bit number. Any unique value works. [ASM]
- `XNKEY` (16 bytes): only handed to `XNetRegisterKey`. Any value. [ASM]
- `XNADDR` (36 bytes): the game never looks inside it. It passes it to
  `XNetXnAddrToInAddr` and `XNetXnAddrToMachineId`, compares whole structs (matchmaking
  compares a result's host address with its own `XNetGetTitleXnAddr`), and embeds it in
  `XSESSION_INFO` and invites. So the content is ours to define. [ASM]
- Machine id from `XNetXnAddrToMachineId` must differ between two players, or
  `ConnectToPeers` treats the other player as itself. Ours is derived from the xuid,
  so two different player names give different ids. [ASM + RUN for the value]
- `IN_ADDR` from `XNetXnAddrToInAddr`: must be non-zero and is used as the destination
  of every packet to that peer, always with port 1000. `XNetInAddrToXnAddr` must give
  back the same `XNADDR`. This is the hook for our address mapping. [ASM]

## 3. xlive functions that must become real

Minimum for two players to see each other and connect (milestone 1 and 2):

| # | Function | What it has to do |
|---|---|---|
| 5300 | XSessionCreate | Host: make XNKID/XNKEY, register the session with the server. Joiner: remember the given info |
| 5322 | XSessionModify | Update flags and slots on the server |
| 5330 | XSessionDelete | Remove the session from the server |
| 5276, 5277 | XUserSetProperty, XUserSetContext | Keep the values; send them with the session (they are the searchable data) |
| 5321 | XSessionSearch | Procedure 1 (region search) and 3 (by host xuid). Return results with properties |
| 5320 | XSessionSearchByID | Look up one session |
| 5312, 5256 | XFriendsCreateEnumerator, XEnumerate | Return real `XONLINE_FRIEND` items |
| 5264 | XUserAreUsersFriends | Answer from the friends list |
| 57, 60 | XNetXnAddrToInAddr, XNetInAddrToXnAddr | Peer table (section 4.3) |
| 55, 56, 63 | XNetRegisterKey, XNetUnregisterKey, XNetUnregisterInAddr | Bookkeeping for the peer table |
| 65, 66 | XNetConnect, XNetGetConnectStatus | Start hole punching / relay; report PENDING until the path works |
| 21, 25, 16, 11 | XWSARecvFrom, XWSASendTo, XWSAGetOverlappedResult, XSocketBind | Translate game address <-> real address, wrap/unwrap relay packets |
| 73, 64 | XNetGetTitleXnAddr, XNetXnAddrToMachineId | Already usable; XNADDR layout becomes section 4.3 |
| 651 | XNotifyGetNext | Deliver `XN_LIVE_CONNECTIONCHANGED`, later invites |

For invites (milestone 3): 5208 XShowGameInviteUI, 5315 XInviteGetAcceptedInfo,
notification `02000002`.

Can stay as stubs for now: 5318, 5332, 5325, 5326, 5327, 5336 (success is enough; the
server only needs slot counts), 69 XNetQosListen, 5317/5329/5281 stats, 5319
XSessionSearchEx, 5305/5306/5309/5344/5345 storage, 5339/5282/5273 remote profile and
gamer picture (orbs show a blank picture), voice.

## 4. Proposed architecture

```
 Fable3.exe (A)                                         Fable3.exe (B)
   xlive.dll  <---- UDP game data, direct or relayed ---->  xlive.dll
      |  TCP control                                TCP control |
      +---------------------> f3server <------------------------+
                     (accounts, friends, sessions, invites, UDP relay)
```

### 4.1 Server (one small program)

- **Control channel**: one TCP connection per player, line-delimited JSON. Low traffic,
  easy to debug with a text log.
- **Directory**: players (name -> xuid), online state, friends, sessions with their
  properties and contexts, pending invites. All in memory; friends in a small file.
- **Rendezvous + relay**: one UDP port. Used to learn each player's public address
  (for hole punching) and as a fallback relay when a direct path fails.

Recommended language: **Rust** (tokio). The launcher is already Rust, the toolchain is
installed, it builds one static exe for Windows or Linux, and async UDP relay is what
tokio is good at. Go would be equally fine; nothing here needs more.

### 4.2 Client side in `xlive.dll`

A new `coop.cpp` with one background thread owning the TCP connection. Settings come
from the launcher through the environment, as today: `F3L_SERVER=host:port`,
`F3L_PLAYER`, and `F3L_PORT` (real UDP port, default 1000) for two instances on one PC.
Session calls with an overlapped structure can then complete truly asynchronously
(today they complete inside the call).

### 4.3 Address mapping

`XNADDR` (36 bytes, our own layout, valid only between our DLLs):
```
ina          4   virtual address, see below
inaOnline    4   public IPv4 as seen by the server
wPortOnline  2   public UDP port as seen by the server
abEnet       6   02 + low 4 bytes of xuid + 00
abOnline    20   xuid (8) | LAN IPv4 (4) | LAN port (2) | flags (1) | zero
```
The **virtual address** is `10.254.x.y` built from the low 16 bits of a server-assigned
player number. The game only ever sees virtual addresses with port 1000.

The DLL keeps a peer table `virtual IN_ADDR <-> {xuid, public ip:port, LAN ip:port,
chosen path}`:
- `XNetXnAddrToInAddr` adds the peer and returns its virtual address.
- `XNetConnect` starts probing: LAN address first, then the public address (both sides
  are told by the server to send at the same moment), and after 2 s falls back to
  relay. `XNetGetConnectStatus` returns PENDING, then CONNECTED.
- `XWSASendTo` replaces the virtual destination by the chosen real address (or wraps the
  datagram for the relay). `XWSARecvFrom` / `XWSAGetOverlappedResult` replace the real
  source by the virtual address and port 1000 before the game sees it. Unknown sources
  are announced by the server first, so an incoming link request always has an entry.
- `XSocketBind` to port 1000 binds the real port from `F3L_PORT`. This is what allows
  two instances on one PC.

### 4.4 Friends and invites

- Friends are name pairs stored on the server. The launcher gets a small "Friends"
  box (add by name). Everything else comes from the directory.
- `XONLINE_FRIEND` is filled as: xuid, gamertag, `dwFriendState` = online (0x01) +
  joinable (0x10) when the friend has a session, `sessionID` = that session's XNKID,
  `dwTitleID` = `4D53090A`.
- `XShowFriendsUI` (the call the Sanctuary LIVE room really makes, section 1.8) and
  `XShowGuideUI` open our own friends window. First version: a plain Win32 window owned by
  the DLL (the game is borderless or windowed through the launcher), listing friends with
  "Join" and "Invite". A later version can draw inside the game through `XLiveRender`.
- `XShowGameInviteUI` has no recipient list (the guide picked it). It opens the same
  window in "invite" mode.
- Receiving: the server pushes the invite; the DLL stores an `XINVITE_INFO` (inviter,
  invitee, title id, host `XSESSION_INFO`, `fFromGameInvite = TRUE`) and queues
  `XN_LIVE_INVITE_ACCEPTED`. The game shows its own confirmation box.

## 5. Wire protocol sketch

Control channel (TCP, one JSON object per line, `"t"` is the message type):

```
C>S hello        {t, ver, name, title:"4D53090A", lan:"192.168.1.20:1000"}
S>C welcome      {t, xuid, vaddr:"10.254.0.7", udp_token, relay:"host:port"}
C>S friends_get  {t}                     S>C friends {t, list:[{xuid,name,online,session}]}
C>S friend_add   {t, name}
C>S sess_create  {t, id, key, flags, pub, priv, ctx:{id:val}, props:{id:{ty,val}}}
C>S sess_update  {t, id, flags?, pub?, priv?, filled?, ctx?, props?}
C>S sess_delete  {t, id}
C>S sess_search  {t, req, proc, max, ctx, props}   S>C sess_results {t, req, list:[session]}
C>S sess_by_id   {t, req, id}                      S>C sess_results {t, req, list:[session]}
C>S connect      {t, to_xuid}            S>C peer {t, xuid, name, vaddr, pub, lan, punch_at}
C>S invite       {t, to_xuid|"friends", session}   S>C invited {t, from_xuid, from_name, session}
S>C presence     {t, xuid, online, session?}
both ping/pong
```
`session` = `{id, key, host:{xuid, vaddr, pub, lan}, flags, open_pub, open_priv,
filled_pub, filled_priv, ctx, props}`.

Search rules on the server: procedure 3 = property `20000011` equals; procedure 1 =
`1000000A` equals, `5000000B` between `5000000F` and `5000000D`, `5000000C` between
`50000010` and `5000000E`, and `10000012`/`10000018`/`10000019` ignored at first (with
two players the bucket would hide them from each other). [GUESS on the comparison
operators; they lived in Microsoft's matchmaking configuration, not in the exe]

UDP (same port for rendezvous and relay), 1-byte type in front:
```
01 REGISTER  token(8)                       client -> server, repeated until acked; server learns pub ip:port
02 REG_ACK   pub ip(4) port(2)              server -> client
03 PROBE     from_xuid(8) nonce(4)          client -> client, hole punch and path test
04 PROBE_ACK from_xuid(8) nonce(4)
05 RELAY     to_xuid(8) from_xuid(8) data   client -> server -> client
```
Direct game datagrams are sent **unchanged** (no prefix). XRNM packets cannot be
confused with ours as long as the first byte of an XRNM packet is never 01..05 from an
unknown source; to be safe types 01..05 are only accepted from the server address, and
PROBE uses a 4-byte magic instead if the packet captures show a clash. [GUESS, to be
checked against real packet dumps]

## 6. Confirmed and assumed

Confirmed in a real run (LIVE mode, main menu, 2026-12-23 23:09):
- The game starts, reaches the main menu and character selection, no crash.
- Socket: VDP, `0.0.0.0:1000`, non-blocking, overlapped receive of 1264 bytes.
- Presence session is created automatically with flags `0x32F`, slots 1 + 1, empty
  `XSESSION_INFO` on entry; nine properties and two contexts are set;
  `XSessionJoinLocal` uses the private slot.
- Privilege checks 252 and 254; storage requests listed in 1.7.
- 20 s after the session: `XFriendsCreateEnumerator(user 0, start 0, count 100)` and one
  `XEnumerate` with a 51200-byte buffer. We return no friends; the game then asks
  `XGetOverlappedExtendedError` and gets `0x80070012` (no more files).
- No `XSessionStart`, no search and no packet sent or received at the main menu or in
  character selection.

From disassembly only:
- Everything in 1.4, 1.5 and 1.6, the meaning of the property ids, the friend state
  bits, the notification ids, port 1000 for all peers.

Assumed:
- Plain UDP is an acceptable stand-in for VDP between two of our DLLs.
- Search comparison operators (section 5).
- The game treats `XNADDR` as opaque everywhere (true for every call site read; XRNM
  internals were not read completely).
- `XN_LIVE_CONNECTIONCHANGED` is needed before co-op or invites work.

Also confirmed in the second run (section 1.8): `XSessionModify`, `XSessionStart`,
`XNetQosListen`, stats calls, `XShowGuideUI` and `XShowFriendsUI` as the co-op entry point,
and that saves are shared between local and LIVE mode with one xuid.

Still unknown: why the region property stays 0 (no searches happen until it changes), the matchmaking (`XSessionSearchEx`) procedure numbers, the meaning of
properties `18`, `19`, `1B`, `1D`, what the QoS data blob contains, whether a SecuROM
check sits in the co-op path.

## 7. Implementation plan

1. **DLL groundwork, no server** (small): send `XN_LIVE_CONNECTIONCHANGED`; keep
   properties/contexts in memory; make `XSocketBind` honour `F3L_PORT`; real peer table
   with virtual addresses. Check: game still reaches the menu; log shows presence going
   past CREATING once in the world.
2. **Milestone 1: two players see each other as orbs** (one PC with two instances, or
   two PCs on one LAN). Server v0: hello, sess_create/update/delete, sess_by_id, and a
   friends list in which everyone on the server is everyone's friend (the game only
   searches for strangers when orb visibility is "everyone", see 1.8). No NAT: peers use LAN addresses directly, and on one PC
   `127.0.0.1` with two different `F3L_PORT` values. Done when both logs show a
   search result, `XNetRegisterKey`, `XNetXnAddrToInAddr`, SEND and RECV lines to each
   other, and an orb is visible in game.
   Note for one PC: two instances need two player names (two profiles); whether the
   SecuROM chain allows a second instance is untested.
3. **Milestone 2: co-op.** Player A joins B, either through B's orb or (simplest to
   build first, no orb needed) through a "Join" in our friends window, which injects
   `XN_LIVE_INVITE_ACCEPTED` with B's session info. Expected
   new calls: `XSessionModify`, `XNetQosListen`, `XSessionJoinRemote`, `XSessionStart`,
   joiner `XSessionCreate` without HOST. Fix whatever the game needs from those.
4. **Friends**: server friend list, launcher box, 5312/5256/5264.
5. **Invites**: 5208, 5315, notification.
6. **Internet play**: UDP register, hole punching, relay fallback.
7. **Nice to have**: storage (gifts for offline players), gamer pictures, stats.

## 8. How to capture more

`F3L_LIVE=1` plus the current DLL logs every session, search, friends, invite, storage
and XNet call with full arguments, and the first 96 packets in each direction with
address and the first 48 bytes (`SEND` / `RECV` lines). The log is rewritten at every
start; copy it before starting again.

## 9. What is built (2026-12-24)

Server v0 and the DLL side of milestone 1 exist. Where this section differs from the
sketches in sections 4 and 5, this section is what the code does.

**Server** `f3server\` (Rust, standard library only, no crates; built copy in
`bin\f3server.exe`, started with `start-coop-server.bat`). One port, default 31003, TCP and
UDP. It keeps one record per signed-in player (xuid, name, virtual address, session text,
UDP address), tells every player about every other player, and forwards game packets.
Everyone on the server is everyone's friend. No accounts or passwords.

**Protocol as built** (text lines instead of JSON, so the DLL needs no JSON code):
```
TCP  client: HELLO 1 <xuid hex> <name>          server: WELCOME <vip> <token hex>
     client: SESSION <xnkid> <xnkey> <flags hex> <public> <private> <values hex | ->
     client: NOSESSION | PING                    server: PONG
     server: PEER <xuid> <vip> <name> <session fields as above | ->      GONE <xuid>
UDP  "F3" 01 <token 8>            binds the sender's UDP address to the player (every 2 s)
     "F3" 02 <vip 4> <payload>    to the server: destination vip; from the server: sender vip
```
`values` is a row of 12-byte entries: id (4 bytes) + value (8 bytes), properties and
contexts mixed (a context id has no type in its top four bits).

**DLL** `f3xlive\coop.cpp`. Active only in LIVE mode with a server set (`F3L_SERVER`, or
`server=host:port` in `my_new_launcher\coop.ini`); otherwise everything behaves as before.
- A thread keeps the TCP link, reconnects, and holds the player list in memory. Friends
  lists and searches are answered from that list at once, nothing waits on the network.
- `XSessionCreate` (host), `XSessionModify`, `XSessionDelete`, `XUserSetProperty`,
  `XUserSetContext` publish the session. `XFriendsCreateEnumerator` + `XEnumerate` return
  the other players (joinable when their session has `JOIN_VIA_PRESENCE_DISABLED` cleared).
  `XSessionSearchByID`, `XSessionSearch`, `XSessionSearchEx` return real results with the
  host's properties and contexts.
- Addresses: every player gets `10.254.x.y` from the server. `XNetGetTitleXnAddr`,
  `XNetXnAddrToInAddr`, `XNetInAddrToXnAddr` work on those.
- Packets: **relay only** for now (no direct path, no NAT work needed). The game's VDP
  socket is emulated: sends to `10.254.x.y` are wrapped and sent to the server; our thread
  receives, unwraps and completes the game's overlapped receive with sender
  `10.254.x.y:1000`. If port 1000 is taken (second game on one PC) any free port is used.
- A second game on the same PC logs to `logs\xlive_<pid>.log`.

**Tested** with `f3xlive\test\nettest.cpp` (build: `build\nettest\build.bat`): two
processes load `bin\xlive.dll`, make the game's calls in the game's order, find each other
through the friends list and `XSessionSearchByID`, and exchange packets through the
server. Both pass, locally and over the internet against the deployed server.

**One real game against the server** [RUN] (2026-12-24, capture
`logs\captures\2026-12-24_live_coop_server.log`): signed in 4 ms after start-up, got
`10.254.0.2`, relay confirmed, bind to port 1000 and the overlapped receive on the emulated
socket accepted, session created and published, `XSessionModify` to `0x2F` published as
joinable, two friends reads answered with 0 friends (nobody else was on the server). The
game behaved as before.

**Two real games (2026-12-24, 01:25):** players `Insane` and `NotInsane`, both through the
deployed server. Works: both heroes stood in one world. Seen in the log of the joining side
(`logs\captures\2026-12-24_0125_coop_two_players_host.log`): the peer arrived as a server
push; the other game opened the XRNM link (first packet 113 bytes with its xuid and name);
one 37-byte position packet per second each way (the orb); then on joining
`XSessionSearchEx` procedure 3 by xuid returned the host's session, the game ended and
deleted its own session, created a non-host session from the host's XNKID/XNKEY/XNADDR, and
called `XSessionStart`, `XNetConnect`, `XSessionJoinLocal`, `XSessionJoinRemote`. Every
packet went through the relay. Not looked at yet: the host side's log, a longer session,
leaving co-op and returning to one's own world, more than two players.

**Deployed server:** `fable.insane.software:31003` on the user's own Linux machine, systemd
unit `f3server.service`, binary `/opt/f3server/f3server` (static musl build), user
`f3server`, ufw 31003 tcp+udp. Watch it with `journalctl -u f3server -f` (its own time
stamps are UTC).

**Players window and invitations (2026-12-24, `f3xlive\overlay.cpp`):** the game sends an
invitation with `XShowGameInviteUI(user, no recipients)` (the guide picks) and learns of an
accepted one from notification `0x2000002`, after which it calls `XInviteGetAcceptedInfo`
and requires title id `0x4D53090A` (`Fable3.exe` 0xb74740). Our window is drawn in
`XLiveRender`; keys are polled (F8, Up/Down, Enter, J, Esc) while the game window is in
front. Invite: `INVITE <xuid>` to the server, which sends `INVITED <xuid>` to that player,
who gets a notice and accepts in the window. Join: no server message, the peer's published
session is handed to the game directly (`fFromGameInvite` FALSE). Tested with
`f3xlive\test\uitest.cpp` only; what the game does with the notification is not seen yet.
`F3L_TEST_ACCEPT_INVITES=1` accepts invitations without the window (test harness only).

**Not built yet:** direct peer-to-peer packets,
server-side search filters, online storage, anything about voice.

**Next test:** two players (two PCs, the repository cloned on both, different player names,
LIVE mode): each should get the other in its friends list (`friend ... state 13` in the
log), then `XSessionSearchByID`, `XNetXnAddrToInAddr` and the first `SEND`/`RECV relay`
lines. What the game does after that is unknown; both `logs\xlive.log` files are needed.
If a friend is listed but no search follows, look at the friend-state bits and the title id
the game checks (section 1.4).
