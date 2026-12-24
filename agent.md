# Fable 3 launcher project: agent notes

Living document. Update it whenever a finding, fix or decision changes.
Last updated: 2026-12-24 (SecuROM SMS service integrated into xlive.dll; F3Secu.exe no longer needed).

## Goal

Make the Steam version of Fable 3 (2010, 32-bit, v1.1.1.3) boot and play on Windows 11,
then replace the Games for Windows Live (GfWL) co-op with our own server.

## Repository

https://github.com/InsaneSoftware/Fable-III-Coop (private), branch `main`. The repository
root is this `my_new_launcher` folder, not the game folder. Two sessions work in it: commit
only what belongs together, pull before pushing, and rebuild + commit the three binaries
(`Fable3Launcher.exe`, `bin\xlive.dll`, `bin\f3server.exe`) with the source change they
belong to, because the second test PC only clones and runs.

## Hard rules

- NEVER modify, rename or delete an original game file.
- Everything we make lives in `my_new_launcher\`. Deleting that folder must give back a stock install.
- `fable_edit_user2\` and `xlivelessness\` are reference material: read only.
- In-memory patches at runtime are allowed (no file on disk changes).

## Findings

### Why the game does not boot
- `Fable3.exe` statically imports `xlive.dll` (GfWL). It is not installed on this PC
  (not in `SysWOW64`, no GfWL/Fable III registry keys). The Windows loader refuses to start
  the process, so there is no crash log.
- Steam's `installscript.vdf` should run `SupportFiles\G4W\gfwlivesetup.exe` (GfWL 3.5 web
  installer) but it did not install anything.
- All other runtimes are present: `d3dx9_42`, `X3DAudio1_7`, `XInput1_3`, VC++ 2005/2008/2010 x86.

### Start chain
`Steam -> FableLauncher.exe -> F3Secu.exe (SecuROM v7 "SMS" service) -> Fable3.exe`
- `Fable3.exe`: plain unpacked MSVC x86 binary. Imports: KERNEL32, USER32, SHELL32, WS2_32,
  RPCRT4, ole32, d3dx9_42, X3DAudio1_7, DSOUND, XINPUT1_3, xlive, binkw32, steam_api, GDI32,
  OLEAUT32, d3d9, DINPUT8.
- `binkw32.dll` imports `WINMM.dll`, so a `winmm.dll` proxy loads before the game's entry point
  (trick from `fable_edit_user2`). Not used by us yet.
- `Fable3.exe.cfg`: GfWL title id `4D53090A`, title version `10000283`, original xlive target 3.2.3.0.
- The game talks to `F3Secu.exe` through shared memory `-=[SMS_Fable3.exe_SMS]=-` and window
  messages (from the `fable_edit_user2` write-up). We keep the stock SecuROM chain; the
  replacement described there is NOT part of this project unless the stock chain fails.

### The 102 xlive.dll imports of Fable3.exe (by ordinal)
1, 2, 3, 4, 6, 11, 16, 21, 25, 27, 51, 52, 53, 55, 56, 57, 60, 63, 64, 65, 66, 69, 73, 651, 652,
1082, 1083, 5002, 5005, 5007, 5008, 5016, 5017, 5030, 5034-5038, 5208, 5215, 5216, 5251, 5252,
5254, 5256, 5260, 5262-5267, 5270, 5273, 5275-5278, 5280-5282, 5294, 5297, 5300, 5303, 5305,
5306, 5309-5315, 5317-5322, 5324-5327, 5329-5332, 5336, 5337, 5339, 5344, 5345, 5350, 5355,
5356, 5360, 5365, 5372, 5374, 5376.

### Reference code: `xlivelessness\`
- 2019 snapshot of XLLN (github.com/shayaantx/xlivelessness), ~7,000 lines C++, GPL v2,
  written for Halo 2.
- Has 74 of the 102 functions. Missing 28:
  16, 21, 25, 64, 5017, 5034, 5035, 5036, 5037, 5038, 5266, 5273, 5282, 5294, 5297, 5306, 5309,
  5313, 5319, 5339, 5350, 5355, 5356, 5360, 5365, 5372, 5374, 5376.
- Names and argument counts, verified against call sites in `Fable3.exe` (all stdcall;
  5376 is XMarketplaceCreateOfferEnumeratorByOffering with 6 arguments, not GetImageUrl): 16 XWSAGetOverlappedResult, 21 XWSARecvFrom, 25 XWSASendTo,
  64 XNetXnAddrToMachineId, 5017 XLivePBufferFree, 5034 XLiveProtectData, 5035 XLiveUnprotectData,
  5036 XLiveCreateProtectedDataContext, 5037 XLiveQueryProtectedDataInformation,
  5038 XLiveCloseProtectedDataContext, 5266 XShowMessageBoxUI, 5273 XUserReadGamerpictureByKey,
  5282 XUserReadGamerPicture, 5294 XLivePBufferGetByteArray, 5297 XLiveInitializeEx,
  5306 XStorageEnumerate, 5309 XStorageBuildServerPathByXuid, 5313 XPresenceInitialize,
  5319 XSessionSearchEx, 5339 XUserReadProfileSettingsByXuid,
  5350 XLiveContentCreateAccessHandle, 5355 XLiveContentGetPath, 5356 XLiveContentGetDisplayName,
  5360 XLiveContentCreateEnumerator, 5365 XShowMarketplaceUI,
  5372 XMarketplaceCreateOfferEnumerator, 5374 XMarketplaceGetDownloadStatus,
  5376 XMarketplaceCreateOfferEnumeratorByOffering.

### This PC
Windows 11 Pro 26300, Ryzen 9 5900X (24 threads), RTX 5070, 2560x1440 @ 165 Hz.
Tools: Rust stable (x86_64 host; needs `i686-pc-windows-msvc` only if we build 32-bit Rust),
VS 2022 Build Tools (MSVC 14.44, toolset v143, Windows SDK 10.0.26100). No .NET SDK.

## Decisions

| Topic | Decision | Reason |
|---|---|---|
| GfWL | Our own `xlive.dll` (`f3xlive\`), written from scratch for Fable's 102 imports | The 2019 XLLN snapshot has no-argument stubs for functions Fable calls with arguments (5264, 5317, 5320, 5321, 5324) and 41 debug-breaks; it would corrupt the stack. Only its `xdefs.h` struct definitions are reused |
| DLL language | C++ (toolset v143, static CRT, x86) | Must be a 32-bit DLL; struct header is C++ |
| Launcher language | Rust + egui (eframe 0.29) | One exe, no runtime |
| Game folder | No files outside `my_new_launcher` | Launcher prepends `my_new_launcher\bin` to PATH of the game process. CONFIRMED working through FableLauncher -> F3Secu -> Fable3 |
| SecuROM | Our own SMS service in xlive.dll replaces the F3Secu.exe chain | Activation is hardware-tied and fails on other PCs; our service forges the DRM blob at runtime, passes all 7 spot checks, and applies the launcher-gate and multi-instance patches in memory. Based on `fable_edit_user2\Fable3SmsGeneric` (GPL v2). F3Secu.exe is no longer needed. |
| Sign-in | One local (offline) profile, user index 0 | Enough for single-player; `F3L_LIVE=1` switches to "signed in to LIVE" for later co-op work |
| Licence | `xdefs.h` is GPL v2 (XLLN), so the DLL is GPL v2 if distributed | |

## Layout

```
my_new_launcher\
  agent.md              this file
  README.md             what this is, how to install on another PC, how to build
  .gitignore            keeps build output, logs, profiles, personal settings out of git
  Fable3Launcher.exe    the launcher (copy of build\launcher\release\Fable3Launcher.exe)
  launcher.ini          launcher options, key=value (written by the launcher)
  backup\               VideoOptions.xml.orig (one-time copy) and saves\<timestamp>\ (save backups)
  f3xlive\              xlive.dll source: core.cpp user.cpp net.cpp coop.cpp ui.cpp voice.cpp dump.cpp gfx.cpp sms-discovery.cpp sms-service.cpp common.h xdefs.h sms-discovery.h sms-service.h xlive.def
  reshade\              ReShade32.dll, shaders, its settings, log and cache (optional graphics add-on)
  coop-design.md        co-op research and server design (section 9 = what is built)
  f3server\             co-op server source (Rust, no crates); built copy is bin\f3server.exe
  coop.ini              server=host:port for LIVE mode (remove to switch co-op off)
                        Now fable.insane.software:31003: the user's own server (SSH host alias `sot`),
                        systemd unit `f3server.service`, binary /opt/f3server/f3server (static musl build:
                        `RUSTFLAGS="-C linker=rust-lld" cargo build --release --target x86_64-unknown-linux-musl`),
                        ufw 31003 tcp+udp, logs: `journalctl -u f3server`
  start-coop-server.bat starts bin\f3server.exe on port 31003
  starter-save\         copy of the user's save with co-op unlocked (autosave of 2026-12-23 23:48). With
                        `F3L_STARTER_SAVE=1` (launcher option) the DLL copies it into
                        `Saved Games\Lionhead Studios\Fable 3\<XUID>\` when that folder holds no `*.bin`
                        save yet; it never overwrites. Without the variable nothing is copied.
                        `starter-save\profile\` holds the two profile records that are copied along.
                        Confirmed by the user 2026-12-24: the save loads under a new player name.
  launcher\             Rust launcher source
  bin\xlive.dll         built DLL (plus .pdb, not in git)
  bin\f3server.exe      built co-op server for Windows (the live one runs on Linux, see coop.ini above)
  build\                intermediate files (safe to delete)
  logs\xlive.log        every call the game makes into our DLL (rewritten each start)
  logs\sms-service.log  SMS service status (SecuROM replacement)
  logs\sms-service-trace.log  raw SMS query trace (every SecuROM spot check)
                        a second game on the same PC writes logs\xlive_<pid>.log
  logs\captures\        kept logs of the research runs (named by date and what was done)
  profile\<name>\       profile settings the game stores through GfWL (setting_<id>.bin)
```

Build the DLL:
`"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\MSBuild\Current\Bin\MSBuild.exe" f3xlive\f3xlive.vcxproj -p:Configuration=Release -p:Platform=Win32`

Build the launcher (from `launcher\`), then copy the exe to `my_new_launcher\`:
`set CARGO_TARGET_DIR=..\build\launcher` and `cargo build --release`

Environment variables read by the DLL: `F3L_PLAYER` (name, max 15 chars, [A-Za-z0-9_-]),
`F3L_LIVE=1` (report "signed in to LIVE"), `F3L_SERVER=host[:port]` (co-op server; overrides
`coop.ini`), `F3L_PRELOAD` (add-on DLLs, see the ReShade section). The xuid is derived from the
name (FNV-1a), so the same name always owns the same profile and the same saves, and two
players on one server must use different names.

In git: sources, docs, `Fable3Launcher.exe`, `bin\xlive.dll`, `bin\f3server.exe`, `coop.ini`,
`reshade\` (without its downloads, cache and log). `logs\` is not in git at all since
2026-12-24 (user: no logs on GitHub); `logs\captures\` stays on the dev PC only, so the
capture names in the documents point at local files. Older commits still hold the five
captures. The folder may have any name and place (see README). The three binaries are
committed on purpose so a second PC can test without build tools; rebuild and commit them
together with the source change they belong to.

## How the DLL behaves

- Every call is logged; per-frame calls are rate limited.
- Overlapped operations complete immediately (event set, completion routine called) and the
  function returns ERROR_IO_PENDING.
- Every enumerator (achievements, DLC, marketplace) is empty. The friends list is empty too,
  unless a co-op server is in use: then it holds every other player on that server.
- Profile settings are stored on disk and returned on the next start.
- Protected data (5034-5038) is wrapped in a 12-byte header ("F3PD", flags, length), not
  encrypted. Not compatible with data protected by real GfWL.
- Sockets pass straight through to Winsock (protocol 254 "VDP" becomes UDP).
- Sessions, storage and searches succeed locally with empty results.
- With a co-op server (LIVE mode and `coop.ini` or `F3L_SERVER`; see `coop-design.md` section 9):
  the hosted session is published, friends and searches are answered from the server's player
  list, players get virtual addresses `10.254.x.y`, and the game's UDP socket is emulated so
  that every game packet travels through the server. The UI functions (`XShowFriendsUI`,
  `XShowGuideUI`, `XShowGameInviteUI`) still show nothing, and there are no invites yet.
- Voice: a silent IXHVEngine object (20 methods).

## Tools used for analysis (scratchpad, not kept)

- Import parser: list the xlive ordinals in the game exe's import table.
- `xargs.py`: capstone linear sweep of `.text`, counts pushes before each call to an xlive
  import to get argument counts. Counts are upper bounds (earlier pushes for an outer call are
  included) and can be low when a jump interrupts the pushes; read the site when in doubt.

## Fixes and results so far

1. Missing `xlive.dll` -> our DLL on PATH. Game process starts.
2. Crash 0xC0000005 at `Fable3.exe+0x340B89` about 30 s in (after the intro videos): the game
   calls method +0x40 (GetDataReadyFlags) on the voice engine without checking that
   XHVCreateEngine succeeded. Fix: return a silent engine object instead of E_FAIL.
3. After fix 2 the game ran from 22:38 to 22:40 with no crash record and wrote its profile
   settings (`63E83FFF` 112 bytes, `63E83FFE` 1000 bytes). The user confirmed the main menu;
   no new game / save / load test yet.
4. "Improper shutdown detected" box on the start after a crash is the game's own message; OK
   continues.

Observed start-up sequence (from the log): XLiveInitializeEx(version 0x32000300) ->
XNetStartup -> XOnlineStartup -> listeners -> XUserGetSigninInfo -> socket bind UDP port 1000 ->
XLiveOnCreateDevice -> XLiveContentCreateEnumerator(16) -> XHVCreateEngine ->
XUserReadProfileSettings(63E83FFF, then 10040002, then 63E83FFE) ->
XMarketplaceCreateOfferEnumerator -> XUserCreateAchievementEnumerator(50) ->
XUserSetContext(4 and 5) roughly once a second.

6. SecuROM SMS service replacement integrated into xlive.dll (2026-12-24). The DLL now
   creates the `-=[SMS_Fable3.exe_SMS]=-` shared-memory descriptor and a message-only
   window on a pump thread, forges a fresh 256-byte DRM blob at runtime (16 ms), and
   answers all 7 spot checks. Two in-memory patches are applied: launcher gate (RVA
   0x21567C, `jz` -> `nop nop`) so the game boots without F3Secu.exe, and multi-instance
   (RVA 0x1CF195) so two copies can run. If the real F3Secu chain is already running (Steam
   launch on an activated PC), the existing service is kept. Source: `sms-discovery.cpp`
   (scans the exe for hash constants) and `sms-service.cpp` (service + blob forgery), based
   on `fable_edit_user2\Fable3SmsGeneric`. Logs to `my_new_launcher\logs\sms-service.log`.
   Not yet tested in the game (DLL built as `xlive_new.dll` because the game was running).

5. Saving and loading confirmed by the user. Saves go through the protected-data functions
   (XLiveProtectData on save; on load XLiveUnprotectData + XLiveQueryProtectedDataInformation,
   flags 1) and are written under `%USERPROFILE%\Saved Games\Lionhead Studios\Fable 3`.
   Because our format is a plain 12-byte header, these saves will not load under real GfWL,
   and real GfWL saves will not load here.

## Roadmap

1. Phase 1: boot and single-player
   - [x] Own xlive.dll with all 102 functions, argument counts verified from call sites
   - [x] Game starts through the stock chain with the DLL loaded from `my_new_launcher\bin`
   - [x] Rust launcher: checks, player name, Play, log view
   - [x] Main menu reached (confirmed by the user, 2026-12-23)
   - [x] New game, save, quit, load works (confirmed by the user, 2026-12-23, player name "Insane")
   - [x] SecuROM SMS service replaced in xlive.dll (2026-12-24); F3Secu.exe no longer needed
   - [ ] Verify spot checks pass in the game (visit Old Repository, Gypsy Camp, etc.)
2. Phase 2: quality of life
   - [x] Launcher options: resolution, windowed/fullscreen, vsync, CPU-core limit, LIVE-mode switch (2026-12-23, see "Launcher options")
   - [x] Skip intro videos and borderless window (launcher options, tested in the game 2026-12-23)
   - [ ] Frame-rate cap: the launcher passes `F3L_FPS_LIMIT=<n>`; the DLL does not act on it yet
   - [ ] Real text entry for XShowKeyboardUI (currently returns the default text)
   - [ ] Show XShowMessageBoxUI text to the player instead of auto-pressing the focused button
   - [ ] Achievements list (needs the game's achievement data)
   - [x] Save backup (launcher button, copies to `backup\saves\<timestamp>\`; copy code not yet clicked in the UI by a person)
3. Phase 3: co-op on our own server
   - [x] Run with `F3L_LIVE=1` and log what the game does with XSession*/XNet*/XStorage*
         (done 2026-12-23: main menu, in the world, Sanctuary LIVE room; captures in `logs\captures\`)
   - [x] Design the lobby + relay server (`coop-design.md`)
   - [x] DLL: send `XN_LIVE_CONNECTIONCHANGED(0x001510F0)` to LIVE listeners in LIVE mode
         (tested 23:45: no problems; region property became `0xB0ED7AAA` once, still no search)
   - [x] DLL groundwork: keeps properties/contexts, peer table with virtual addresses
         (`F3L_PORT` dropped: packets go through the server, the local port does not matter)
   - [x] Server v0 (`f3server`) and DLL side (`coop.cpp`): session publishing, friends list,
         session searches, virtual addresses, packets relayed through the server. Passes the
         two-process test `f3xlive\test\nettest.cpp` (2026-12-24). Not yet run with the game.
   - [x] Run the game in LIVE mode with the server up: behaves as before (2026-12-24: signed in,
         relay confirmed, session published, friends list empty as expected; capture kept)
   - [x] Server deployed on the user's own machine, `fable.insane.software:31003`; the two-process
         test passes against it over the internet
   - [x] Milestone 1 in the game: two players see each other and join (2026-12-24, players
         `Insane` and `NotInsane` through `fable.insane.software`; both heroes in one world,
         user screenshot). Capture: `logs\captures\2026-12-24_0125_coop_two_players_host.log`
         (the `Insane` side only; the other side's log was not collected)
   - [x] Players window and invitations built (`f3xlive\overlay.cpp`, 2026-12-24), drawn inside
         the game from `XLiveRender` (GDI bitmap -> texture -> one quad; device from
         `XLiveOnCreateDevice`). Opens on `XShowFriendsUI` / `XShowGuideUI` /
         `XShowGameInviteUI` or the F8 key (`players_key=` in `coop.ini`; Home is ReShade's menu key); Up/Down, Enter = invite, J = join, Esc = close.
         Server message `INVITE <xuid>` -> `INVITED <xuid>`; accepting or joining queues
         `XN_LIVE_INVITE_ACCEPTED` and `XInviteGetAcceptedInfo` returns the host's session.
         While open the game gets `XN_SYS_UI` 1/0. Tested with `f3xlive\test\uitest.cpp`
         (own Direct3D window, two processes, also through the deployed server).
   - [x] The same in the real game (2026-12-24 01:41, user confirmed): window shows, `Insane`
         invited `NotInsane` at 01:41:37, the guest joined 12 s later (`XSessionJoinRemote` on
         the host). Seen from the host's log only. The window marks players that the game
         has in its session (`XSessionJoinRemote` / `XSessionLeaveRemote`) as "playing with
         you" and does not invite them again (tested in uitest only). Not checked: the J (join) path, and whether
         the window's keys also reach the game.
   - Session ids and keys are now really random (they came from an unseeded `rand()`, so
     every player had the same XNKID `828b78ae d6cd2a95`).

## Launcher options

Source: `launcher\src\` = `main.rs` (UI, Play), `config.rs` (launcher.ini), `video.rs`
(VideoOptions.xml), `backup.rs` (save backup), `win.rs` (hand-declared Win32 calls, no extra crate).

- `launcher.ini` keys: `player`, `core_limit` (0/1), `cores`, `live` (0/1), `fps_limit` (0 = off),
  `skip_intro` (0/1), `borderless` (0/1).
  Written whenever an option changes; unknown lines are kept.
- Display settings are NOT in `launcher.ini`. The game keeps them in
  `%APPDATA%\Lionhead Studios\Fable 3\VideoOptions.xml` (user profile, not a game file): flat XML,
  `<Version>3`, `AdapterOrdinal`, `ScreenResolutionX`, `ScreenResolutionY`, `Fullscreen` and `VSync`
  (`True`/`False`), eight detail levels (0-4, EffectsDetail 0-3 here) and `Calibrated`. The launcher
  reads the file at start, replaces only X, Y, Fullscreen and VSync (all other bytes kept) when
  "Save display settings" or Play is pressed, and copies the untouched file once to
  `backup\VideoOptions.xml.orig`. The game does not rewrite the file on a normal exit.
- `VideoOptionsConfig.xml` (game folder, read only) only maps detail levels to engine values
  (shadow buffer sizes, draw distances, texture pools); nothing about resolution or vsync.
  `PCVideoOptionsApplet\` is a .NET/SlimDX settings program with language folders; not used.
- Tested in the game (2026-12-23): with the file set to 1600x900 / Fullscreen False the game
  window had a 1600x900 client area with a normal title bar; with `core_limit=1`, `cores=8`
  `Fable3.exe` had affinity mask 0xFF from 2 s after it appeared and kept it.
- Core limit: after Play a thread polls for `Fable3.exe` every 250 ms and calls
  SetProcessAffinityMask with the first N logical cores (N counts threads, so 8 = 4 physical
  cores on the 5900X). It keeps watching for 60 s after the first hit in case the process restarts.
- `F3L_LIVE=1` is set only when "LIVE mode (co-op testing)" is ticked; `F3L_FPS_LIMIT=<n>` only
  when the cap is above 0. Not verified from inside the game process.
- `Fable3Launcher.exe --play` presses Play by itself; `--tab=display` (home, display, graphics,
  game, saves, log) opens on that tab.
- Name (user's choice, 2026-12-24): the launcher is called "Insane Fable III Coop Mod" (window
  title and header). The file is still `Fable3Launcher.exe`.
- Game folder (2026-12-24): `launcher.ini` key `game_dir`. Empty = find it: the folder our
  folder sits in, else `<drive>:\{Steam,SteamLibrary,Program Files (x86)\Steam,Games\Steam}\steamapps\common\Fable 3`
  on drives C to Z. When `Fable3.exe` is not there, the Home tab shows a "Game not found" card
  with "Choose folder…" (Windows folder dialog, `win::pick_folder`); a folder without
  `Fable3.exe` is refused. When found, the same row sits under Ready to play > Details.
  Tested with a copy of the exe run from another folder: auto-detect found the Steam folder,
  and `game_dir=C:\Windows` showed the card. The dialog itself was not clicked through.
- No `VideoOptions.xml` (a PC where the game never ran; user's request 2026-12-24): the
  Display tab shows start values, a 1920 x 1080 window (screen size if smaller), VSync on,
  NOT borderless (`borderless` is set to 0 at launcher start while the file is missing).
  Play or Save writes the file from a built-in template (same layout and detail levels as the
  file the game wrote on the dev PC) and creates the folder. Covered by a unit test and a
  capture with a fake APPDATA; not tried with a real game start on a PC without the file.
- Starter save (2026-12-24): `launcher.ini` key `starter_save` (0/1, default 0), switch on the
  Saves tab. On Play the launcher sets `F3L_STARTER_SAVE=1` when the switch is on and
  `starter-save\` holds a `.bin` file; the switch is greyed out without such files. The copy
  itself is done by the DLL. Launcher side checked by capture only, not with a game start.
- Co-op switch (user, 2026-12-24: "co-op works now"): the Game tab switch is called "Co-op"
  (no longer "LIVE mode (co-op testing)") and `live` defaults to 1 when `launcher.ini` has no
  `live` key. An existing `live=0` is kept.
- UI (2026-12-24): tabs Home / Display / Graphics / Game / Saves / Log, Play bar always at the
  bottom. Fonts are read from `C:\Windows\Fonts` at start (Segoe UI, Segoe UI Semibold,
  Palatino Linotype Bold for the title); egui's built-in fonts are the fallback.
- Skip intro videos (in-memory patch, no file changed): `Fable3.exe+0x21BFE0` (file offset
  0x21B3E0, VA 0x61BFE0 at the preferred base; the exe has ASLR, so the launcher reads the real
  base from the module list) queues a start-up logo movie. Its only four callers pass
  `data\art\videos\microsoft_logo.bik` and `lionhead_logo.bik` (both stored in `levels.bnk`).
  The launcher replaces the first instruction `83 EC 08` with `C2 04 00` (`ret 4`) and refuses
  if other bytes are there. It polls every 20 ms; in the test the patch was in 114 ms after the
  process appeared, well before the logos. Tested: without the option the logos show at 5 s and
  12 s after start; with it the loading screen shows at 5-8 s and the title scene at 12 s.
  The XJDHDR "Skip Intro Patcher" does the same by rewriting `levels.bnk`/`levels.bnk.dat`
  (blank videos); not usable here because it changes game files.
- Borderless window: the file has no value for it. With `borderless=1` and the game's own
  setting on windowed, the launcher finds the game's main window after Play, clears the caption
  and frame style bits and moves it to the top-left of its monitor at the configured resolution.
  It keeps checking every 200 ms until the game closes, so the launcher must stay open. Tested
  at 2560x1440: client area 2560x1440, style 0x14000000 (no caption) from 2 s after start.
- Not exposed: detail levels (the in-game menu handles them) and refresh rate.

## Co-op research

Full write-up: `coop-design.md` (observed flow, functions that must become real, server
architecture, wire protocol, plan). Short version:

- Transport is XRNM (statically linked in the exe) over one UDP socket, `0.0.0.0:1000`,
  protocol 254 (VDP). Every peer is addressed as `IN_ADDR` + port 1000.
- "Orbs" = `CLivePresence`: each player hosts a 1+1 slot matchmaking session (flags `0x32F`)
  that advertises region and position as properties; others find it with `XSessionSearch`
  procedure 1 (region) or 3 / `XSessionSearchByID` (friend), then `XNetRegisterKey` +
  `XNetXnAddrToInAddr` and open a link. Co-op reuses the same session through
  `XSessionModify`. Invites arrive as notification `0x02000002` + `XInviteGetAcceptedInfo`.
- Seen in a real LIVE run: the presence session is created at the main menu without player
  action; storage is asked for `items.dat` and `cnpc.dat`; no crash. Everything after that
  (friends, searches, links, co-op) is from disassembly only so far.
- Second run (in the world + Sanctuary LIVE room): the session becomes joinable through two
  `XSessionModify` calls and `XSessionStart`; the LIVE room only calls `XShowFriendsUI`, so
  our own friends window is the co-op entry point on PC. The region property stayed 0 and no
  search or packet was ever made.
- Third run: the region is set when the player changes area. Strangers are only searched
  for when orb visibility is "everyone" (`m_livePresenceMode == 2`); otherwise only the
  friends path runs, which is why the server makes everyone a friend.
- Two real games (2026-12-24), seen from the joining side: the other game opens the XRNM
  link first (113-byte packet carrying its xuid and name), we answer, `XNetGetConnectStatus`
  must say CONNECTED, then both sides exchange a 37-byte position packet every second (the
  orb). Joining: `XSessionSearchEx` procedure 3 on the host's xuid (`20000011`) -> our own
  session is ended and deleted -> `XSessionCreate` without HOST using the host's XNKID/XNKEY
  and XNADDR -> `XSessionStart`, `XNetConnect`, `XSessionJoinLocal`, `XSessionJoinRemote`.
  All of it went through the relay; our own friends window was not needed.
  `XUserAreUsersFriends` still answers FALSE and that did not block the join.
- The DLL logs full arguments of every session/search/friends/invite/storage/XNet call and
  the first 96 packets each way (`SEND`/`RECV` lines, first 48 bytes). Helpers are in
  `f3xlive\dump.cpp`.
- Analysis scripts were in the session scratchpad (not kept): PE import parser, call-site
  index of the xlive thunks (all calls go through `jmp [iat]` thunks at `0x17D1A56..0x17D1CA8`
  and `0x1887784`), function disassembler with string annotation.

## Visual improvements: research (2026-12-23, nothing implemented or tested yet)

What the game offers itself: no anti-aliasing or anisotropy option in its menu. `VideoOptions.xml`
has eight detail levels 0-4. `VideoOptionsConfig.xml` shows what they drive: shadow buffers up to
4096, anisotropy up to 16x, temporal AA from EffectsDetail 1, a built-in supersampling pass from
EffectsDetail 2, bloom/depth of field/radial blur from 2. This PC is at 4 everywhere except
EffectsDetail 3 (whether 4 is selectable is not checked). `Fable3.exe` is already
large-address-aware, so the "4GB patch" other mods apply is not needed.

Options, by how well they fit the no-game-file-changes rule:
1. Driver supersampling (NVIDIA DSR/DLDSR): enable in the NVIDIA app, then pick the new
   resolution (e.g. 3840x2160) in the launcher; the list comes from the display modes, so it shows
   up by itself. No file involved. Biggest gain for a game without AA. Not tried.
2. In-game VSync: a 2011 review reports it caps at 30 fps. Not measured here. If true, VSync off
   in the file plus driver VSync/G-Sync is better on the 165 Hz screen.
3. ReShade (sharpening, SMAA, colour, ambient occlusion) and DXVK (Direct3D 9 on Vulkan; mod
   authors claim smoother frame times and less pop-in, unverified). Both are normally a `d3d9.dll`
   dropped next to `Fable3.exe`, which the rule forbids, and Windows loads the system `d3d9.dll`
   before PATH, so the PATH trick used for xlive.dll does not work. Way in: our `xlive.dll` is
   loaded before the game starts and can repoint the game's imports `Direct3DCreate9` /
   `Direct3DCreate9Ex` to a wrapper DLL kept in `my_new_launcher\bin`. Needs DLL work (f3xlive).
4. Tuning beyond the menu (draw distance, LOD, shadow range, tree distance multipliers in
   `VideoOptionsConfig.xml`) and texture mods (textures live in `.bnk` archives; Nexus "Fable 3
   texture modding" guide) all mean changed game files. Way in without touching them: a file
   redirect in our `xlive.dll` (hook file opens, serve an edited copy from
   `my_new_launcher\override\`). Needs DLL work; one mechanism covers config tweaks and mods.
5. Existing community packs (Nexus: "Fable 3 Fixer" = DXVK + ReShade preset + 4GB patch, several
   ReShade presets, a DXVK config) install into the game folder; use them as reference for
   presets and settings, not as-is.

## Graphics add-on layer: ReShade (2026-12-23, working)

- DLL side (`f3xlive\gfx.cpp`): `PreloadInit()` loads the DLLs named in `F3L_PRELOAD` (full
  paths, `;` separated, only inside `my_new_launcher`). Called from DllMain. Calling it from
  XLiveInitializeEx was tried first and is racy: the game calls that on a second thread while
  the main thread goes on to `Direct3DCreate9`; ReShade needs about 300 ms and was ready only
  12 ms before. From DllMain the order is fixed (hooks ready 17 ms before `Direct3DCreate9` on
  the same thread) and the game started normally in the test.
- ReShade 6.8.0 (32-bit DLL taken out of the official setup exe, not installed) lives in
  `my_new_launcher\reshade\` with `Shaders\`, `Textures\`, `ReShade.ini`, `Launcher.ini`
  (preset written by the launcher), `cache\`, `ReShade.log`. Downloads kept in
  `reshade\_download\`. Shader sources: crosire/reshade-shaders (branch slim) and
  CeeJayDK/SweetFX (MIT, licence in `reshade\licenses\`).
- ReShade does not need to be named `d3d9.dll`: loaded under any name it hooks the system
  `d3d9.dll` itself. `RESHADE_BASE_PATH_OVERRIDE` (set by the launcher) makes it keep every file
  in `reshade\`; without it a non-proxy ReShade would use the game folder. Checked: the game
  folder file list (709 files, size and time) was identical before and after two runs.
- Launcher: card "Graphics", `launcher.ini` keys `reshade`, `fx_smaa`, `fx_sharpen`,
  `fx_vibrance`. On Play it rewrites `reshade\Launcher.ini` from the toggles and creates
  `ReShade.ini` only if missing. In the game the Home key opens ReShade's own menu.
- Tested: game reaches the title screen with ReShade loaded (banner visible), SMAA, CAS and
  Vibrance compile without errors, works together with intro skip and borderless. Not done:
  a side-by-side picture comparison with the effects off, and a longer play session.
- ReShade asks `api.github.com` for its newest version at start (6.9.1 exists); no setting to
  switch that off was found in the DLL.
- Supersampling, first attempt (2026-12-24, FAILED, removed from the launcher): set
  `VideoOptions.xml` to 3840x2160 windowed on the 2560x1440 screen and let the launcher shrink
  the borderless window to the screen, relying on windowed Direct3D 9 Present (the game uses
  SwapEffect 3 = COPY) to scale the picture. Results: the game does create a 3840x2160
  back buffer in windowed mode (ReShade log), so it does not validate against display modes.
  But the window stays 3846x2189 (resolution plus the original frame) whatever the launcher
  does from outside, also with SWP_NOSENDCHANGING, so the game re-enforces its window size
  itself. Shrinking is only refused below the render resolution; equal size works.
  To do it properly it has to happen inside the game process (our DLL): stop the game's own
  resize, and translate client size and mouse coordinates between window and render size
  (GetClientRect, cursor functions, mouse messages). Not started.
- Borderless now always sizes the window to the monitor (tested only with resolution = screen).
- Next in this layer: supersampling done in-process (see above) and DXVK.
  DXVK is a replacement `d3d9.dll`, so it needs the import redirect described in the research
  section, not just a preload.

## Save file format (found 2026-12-24)

Per save set seven files `hero1autosave_<part>.bin` in `Saved Games\Lionhead Studios\Fable 3\<XUID>\`.
- Every file = body + protected 4-byte checksum (our 12-byte `F3PD` header + value) + dword 16
  (size of the protected block). Checksum = CRC-32, standard table, start value 0, no final
  inversion (`Fable3.exe` 0x404260; verified in 0x749830). No player id goes into it.
- `chaptersave`: dword length + XML `<SaveInfo>` with `<PlayerID>`: `u64_upper` = low half of the
  xuid, `u64_lower` = high half. A save with another player's id gives "Your last save game is
  corrupted and cannot be loaded" (through XShowMessageBoxUI, which we auto-confirm, so nothing
  is seen). This is the only thing that ties a save to a player as far as tested.
- `checksumsave`: body = total size of the other six files.
- `herosave`, `mainsave`: 8-byte header + compressed data (not unpacked by us).
- The DLL (`user.cpp`, AdoptSave) rewrites PlayerID and both checksums when it copies the
  starter save. Copying the profile records alone did not help.

## Open questions

- Saves live in `Saved Games\Lionhead Studios\Fable 3\<XUID>\`. The DLL now uses the same
  xuid (`E0000000` + name hash) in local and LIVE mode so both modes share one save folder.
  Verified 2026-12-23: save loads in LIVE mode and the presence session is still created.

- `F3Secu.exe` logs a crash record (0xC0000409 at +0x53E0FD) on every start, right before
  `Fable3.exe` appears, yet the process stays alive and the game runs. RESOLVED: our SMS
  service in xlive.dll replaces the entire F3Secu chain, so F3Secu.exe is no longer needed
  and its crash record is irrelevant. The game can now boot on any PC without SecuROM
  activation (the launcher-gate patch lets it start without the original launcher chain).
- No Steam app manifest matches this install, so Steam does not show the game as running.
- Does the game behave differently with `F3L_LIVE=1`? Yes: it checks privileges 252/254, asks
  online storage for files and hosts a presence session at the main menu. See `coop-design.md`.
- Voice engine slots +0x34/+0x38/+0x3C: order taken from the Xbox interface
  (IsHeadsetPresent, IsLocalTalking, IsRemoteTalking); only +0x34 was seen being called.
