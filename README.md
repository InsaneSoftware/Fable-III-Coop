# Fable III launcher, GfWL replacement and co-op server

Makes the Steam version of Fable III (2010, v1.1.1.3) start and play on Windows 11 without
Games for Windows Live, and replaces its dead online co-op with a small server of our own.

**Status (2026-12-24):** single-player works (new game, save, load). Co-op works: two players on
our own server saw each other and played in one world (first seen 2026-12-24). Tested only
briefly. A players window (F8 in the game) lists who is online and sends invitations;
inviting another player into your world works.

No original game file is changed. Everything lives in one folder of its own, which can sit
anywhere on the PC and have any name. Delete that folder and the install is stock again.

## Screenshots

| | |
|---|---|
| ![Two players in one world](docs/screenshots/coop-two-players.webp) | ![Two players fighting together](docs/screenshots/coop-combat.webp) |
| Co-op through our own server: two players in one world | Playing together |
| ![The players window](docs/screenshots/players-window.webp) | ![An invitation](docs/screenshots/invitation.webp) |
| The players window in the game (F8): who is online, invite or join | An invitation from another player |
| ![The launcher](docs/screenshots/launcher.png) | ![The Sanctuary](docs/screenshots/sanctuary.jpg) |
| The launcher | The game running on our `xlive.dll` (Sanctuary) |

## What is in here

| Part | Folder | What it does |
|---|---|---|
| `xlive.dll` | `f3xlive\` (C++) | Stands in for Games for Windows Live: the 102 functions the game imports. Local profile, saves, and with co-op on the link to the co-op server |
| Launcher | `launcher\` (Rust, egui) | Starts the game with the DLL on its path. Finds the game folder (or lets you choose it). Player name, resolution, borderless, skip intro, CPU-core limit, co-op switch, starter save, save backup, ReShade toggles |
| Co-op server | `f3server\` (Rust, no crates) | Player directory plus packet relay, one TCP+UDP port (31003) |
| ReShade | `reshade\` | Optional graphics add-on, loaded by the DLL from this folder |

Documents: [agent.md](agent.md) is the working log (findings, decisions, roadmap);
[coop-design.md](coop-design.md) describes how the game's co-op works and what was built
(section 9).

## Install on a PC

You need the Steam version of Fable III installed. No build tools are needed: the built
launcher, DLL and server are in the repository.

1. Download the ZIP of the latest release from the repository's Releases page and unpack it,
   or clone this repository, into any folder:
   ```powershell
   git clone https://github.com/InsaneSoftware/Fable-III-Coop.git
   ```
   It does not have to be inside the game folder. Keep the files together: the launcher uses
   the folders next to it (`bin\`, `reshade\`, `starter-save\`, `coop.ini`).
2. Start `Fable3Launcher.exe`. It looks for the game in the folder above its own and in the
   usual Steam libraries on every drive (`...\steamapps\common\Fable 3`). If it finds
   nothing, the Home tab shows "Game not found" with a "Choose folder…" button: pick the
   folder that holds `Fable3.exe`. The choice is kept in `launcher.ini` (`game_dir`).
3. Enter a player name and press Play.

On a PC where the game has never run, the launcher starts it in a 1920 x 1080 window; change
that on the Display tab.

The player name decides which profile and which saves you get
(`%USERPROFILE%\Saved Games\Lionhead Studios\Fable 3\<id made from the name>`), so keep the
same name on a PC. Saves made here do not load under real GfWL and the other way round.

## Co-op test with two PCs

1. Both PCs: install as above and use **different player names**.
2. Both PCs: leave "Co-op" on the Game tab switched on (it is on by default).
   A new player who has no save yet can switch on "Start new players with the co-op starter
   save" on the Saves tab: on the first start the save in `starter-save\` (co-op already
   unlocked) is copied to that player's save folder. Existing saves are never changed.
   The save is rewritten for the new player (it carries its owner's id); loading it under a
   new name is confirmed.
3. Both PCs: `coop.ini` must name the same server. The repository points at the server that
   is already running (`server=host:port`); nothing needs to be forwarded on your router.
4. Both players load a save. Press **F8** for the players window: Up/Down picks a player,
   Enter invites them into your world, J joins theirs, Esc closes. The invited player gets a
   notice and answers with F8, then Enter. Players in the same area also see each other as
   an orb, and joining through the orb works too.
5. Afterwards keep `logs\xlive.log` from both PCs: it records every call the game made.

Seen working in the game: the orb, joining through it, and inviting with Enter. Not checked
yet: joining with J, leaving co-op again, more than two players, a long session. F8 can be
changed with `players_key=` in `coop.ini`.

To switch co-op off, switch off "Co-op" on the Game tab or delete `coop.ini`.

## Running your own server

Windows: `start-coop-server.bat` (runs `bin\f3server.exe 31003`).

Linux: build a static binary on Windows and run it as a service:
```powershell
rustup target add x86_64-unknown-linux-musl
$env:RUSTFLAGS = "-C linker=rust-lld"; cargo build --release --target x86_64-unknown-linux-musl
```
Open TCP and UDP port 31003. The server has no accounts and no password: everyone who signs in
sees everyone else as a friend. Keep the address among people you trust.

## Building

- DLL (Visual Studio 2022 Build Tools, toolset v143, 32-bit):
  ```powershell
  & "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\MSBuild\Current\Bin\MSBuild.exe" f3xlive\f3xlive.vcxproj -p:Configuration=Release -p:Platform=Win32
  ```
  Output: `bin\xlive.dll`. The file is locked while the game runs.
- Launcher (Rust stable), from `launcher\`, with `CARGO_TARGET_DIR=..\build\launcher`:
  `cargo build --release`, then copy `Fable3Launcher.exe` to the top folder.
- Server, from `f3server\`: `cargo build --release`, then copy `f3server.exe` to `bin\`.
- Co-op test without the game: `build\nettest\build.bat` compiles
  `f3xlive\test\nettest.cpp`; run two copies with different `F3L_PLAYER`, `F3L_LIVE=1` and
  `F3L_SERVER=host:port`. Each must print `PASS`.

## Licence and third-party parts

- `f3xlive\xdefs.h` comes from the XLLN project (GPL v2, see `f3xlive\LICENSE-XLLN.txt`), and
  the game-service compatibility layer (`sms-discovery.cpp`, `sms-service.cpp`) is based on
  `fable_edit_user2/Fable3SmsGeneric` (also GPL v2), so `xlive.dll` falls under GPL v2 when
  it is distributed.
- `reshade\` holds ReShade and shaders from crosire/reshade-shaders and CeeJayDK/SweetFX
  (licences in `reshade\licenses\`).
- No game files are included. You need your own copy of Fable III.
