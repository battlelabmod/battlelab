# Code map: a reviewer's guide to Battle Lab

Where each part of Battle Lab lives, how the parts fit together, and how to read the code that is stored as patches. For building and running, see [DEVELOPING.md](DEVELOPING.md).

## Things to know before reading

- **Most of the engine code is in a patch, not in a source tree.** Our C++ for the game lives in [`mod/engine/phobos-qol.patch`](../mod/engine/phobos-qol.patch) (about 53,000 lines, 141 files in December 2026) on top of Phobos v0.5-alpha2. The display code is our own source tree, [`src/ddraw`](../src/ddraw) (started from cnc-ddraw v7.1.0.0). To read the patch as files, run `pwsh scripts/build-phobos.ps1`: it clones Phobos into `src/phobos` and applies the patch. Our own files are then `src/phobos/src/QoL/*`; everything else in the patch is a small change to an existing Phobos file. In the patch itself, search for `+++ b/src/QoL/<File>.cpp` to jump to a file.
- **The game is changed by hooks.** `DEFINE_HOOK(address, name, size)` in the engine code means: when the game reaches this code address, run our function first. The addresses are those of the game's own `gamemd.exe` (YR 1.001; the Steam exe has the same code). A reviewer can read each hook as "at this point in the game's code, also do this". Phobos declares them, and our display DLL (`ddraw.dll`, `src/ddraw/src/hookplace.c`) writes them into the game when it starts: [DEVELOPING.md](DEVELOPING.md) "Stack".
- **Settings are INI keys.** Most features are switched by keys in `uimd.ini [QoL]` (defaults, shipped from [`mod/files/uimd.ini`](../mod/files/uimd.ini)) and `RA2MD.INI [QoL]` (the player's choices, written by the QoL Settings page). Game data changes go in [`mod/overlays/`](../mod/overlays/), merged key by key into the game's own INIs.
- **Design documents in comments.** When a comment names a design document (a file in `docs/` that isn't here), that document holds the reasoning. Those documents are part of the development copy only; the public copy leaves them out, and the comment itself says what the code does.
- **Our own source files start with a header comment** that says what the file is for. Read that first; this map only groups the files. Exceptions: the generated `*.g.h` files, and most of the files in `src/ddraw` that came with cnc-ddraw.

## The parts at a glance

```
 Player's PC                                   Our code
 ───────────                                   ────────
 Battle Lab Setup.exe  ── installs ──────────  mod/installer/installer.c + scripts/install_apply.py
 Battle Lab.exe        ── Play, updates ─────  mod/launcher/launcher.c (skin.h, safefile.h shared with the setup)
   └─ Play.cmd starts gamemd.exe, which loads, by file name:
        ddraw.dll    ── display, window, ────  src/ddraw (our own source)
                        hook placement          (src/hookplace.c)
      ddraw.dll then loads, before the game's own code runs, and places their hooks:
        CnCNet-Spawner.dll (third party; dev copy and Linux play.sh only)
        Phobos.dll   ── game features ───────  mod/engine/phobos-qol.patch  (src/QoL/*)
   gamemd.exe also loads, by file name:
        wsock32.dll  ── LAN + online ────────  mod/engine/net/*.c  (ZeroTier via libzt)
   INI files         ── settings, balance ───  mod/files/, mod/overlays/
```

## Game features (Phobos patch, `src/QoL/`)

The shared declarations are in `QoL.h`; `QoL.cpp` holds the idle-factory readout, the HUD text, the commands that need no file of their own (Next Idle Factory, Attack Move to Cursor, Sidebar Slot 1-10), the colorblind palette and the fast exit. Phobos's command list (`src/Commands/Commands.cpp`) registers our hotkey commands.

| Area | Files |
|---|---|
| Camera and scrolling | `SmoothScroll.cpp`, `ScrollSpeed.cpp` (edge-scroll speed independent of game speed), `Zoom.cpp`, `ScrollDiag.cpp` (developer log) |
| Controls and selection | `BuildMode.cpp` ("Modern" grid controls), `ShiftQueue.cpp` (Shift+click queues orders), `GroupDoubleClick.cpp`, `src/Commands/CycleTypeSelection.cpp` and `CycleSelection.cpp` (backported from a newer Phobos), `src/Commands/SelectCaptured.cpp` |
| HUD | `GroupBar.cpp` (control-group bar), `HudScale.cpp`, `MessageHistory.cpp`, `DefenseRange.cpp`, `UiAnimSpeed.cpp`, `BuildingAnimSpeed.cpp`, `SidebarRows.cpp` (more sidebar rows without Ares), `HeldUnits.cpp` (a unit on hold steps aside, its queue goes on) |
| Drawing and speed | `DrawOrder.cpp` (units drawn back to front in the right order), `PathSkip.cpp` (unit routes found with less work, the same routes) |
| Menus | `SettingsMenu.cpp` (QoL Settings page), `KeyboardMenu.cpp` (Keyboard page), `MenuKit.h` (the pieces both pages share), `MainMenu.cpp`, `EscapeBack.cpp` (Esc = back), `DropDownArrow.cpp` (the lit arrow of an open drop-down), `ButtonPress.cpp` (a pressed button is seen), `NameBox.cpp` (the name is edited only after a click), `PopupFrame.cpp` (our pop-ups' frame, shadow and click-away), `MenuDpi.cpp`, `FactionTheme.cpp`, `CustomizeBattle.cpp`, `GameSpeedLabel.cpp`, `Lang.cpp` (our menu texts in the game's language; the table is `Lang.g.h`, made by `scripts/menu-lang.py` from `mod/lang/*.json`) |
| Skirmish setup | `SkirmishObserver.cpp`, `SkirmishStartSpots.cpp` |
| Custom maps and modes | `CustomMaps.cpp` (the Custom Maps folder), `CustomMapsList.cpp` (the Custom Maps button in Customize Battle), `CustomModes.cpp` (mode packs in the game's mode list), `TerrainPack.cpp` (the player's terrain packs: 2.02a and the others in Terrain Packs). The file checks are shared with the launcher: `mapcheck.h`, `modecheck.h` below |
| Fog, satellites, sensors | `GapFog.cpp` (no black after a Gap Generator is gone), `SensorCount.cpp` (what a Psychic Sensor adds comes off again; two Spy Satellites) |
| Saves | `QuickLoad.cpp` (Ctrl+L), `src/Commands/QuickSave.cpp` |
| Sound | `RA2Music.cpp` (Red Alert 2's soundtrack) |
| Start-up | `RetailExe.cpp` (the CD game's launcher and disc checks, switched off as in the Steam game) |
| Multiplayer hub and rooms | `FriendsHub.cpp` (the Multiplayer hub and the room's extra rows; `FriendsHub.h` is what its parts share), `HubNet.cpp` (calls into the network layer, Room Codes and Friend Codes), `HubFriends.cpp` (the friends list and friend requests), `StartGrace.cpp` (Start Game waits for a late map check), `RoomReady.cpp`, `RoomOptions.cpp` (room options longer than one packet), `NetMapDownload.cpp` (Download map / game mode in a room), `RandomMapRoom.cpp` (the host's random map, sent as its settings), `NetObserver.cpp`, `ChatFilter.cpp` (its word list is `ChatFilterWords.g.h`, made by `scripts/chatfilter-words.py`) |
| Multiplayer match | `TeamPing.cpp` (team pings, built on the game's beacon), `Reconnect.cpp` (a drop pauses the match; Drop after a wait), `NetRejoin.cpp` (rejoin after a crash; `NetRejoin.h` is what its parts share), `NetLoadSave.cpp` (another PC's save loaded as the player here), `NetChat.cpp` (chat in the waiting boxes), `NetTiming.cpp` (input delay), `NetNotice.cpp` (messages from the network layer), `ModVersion.cpp` (version check between players; the version is `Version.g.h`, made from `mod/VERSION`), `NetMapBlock.cpp` (a joiner never takes a map file from the host), `NetSendHold.cpp` (a full send queue holds a frame's orders instead of losing them) |
| Crash reports | `CrashReport.cpp`, plus changes to `src/Misc/ExceptionHandler.*` (the crash dialog's Save Report) |
| Developer and test support | `EvaLog.cpp` (test log of EVA lines), `SyncDiag.cpp` (where two PCs' matches part), `PerfDiag.cpp` (frame-time log), `PathDiag.cpp` (path search log), `GroupMoveDiag.cpp` (group movement trial). All are off unless a test switch is set |
| Test scenes (`src/QoL/Tests/`) | Each plays one scene for a test and does nothing in a normal match: `TestSuperweapons.cpp`, `TestBoris.cpp`, `TestChrono.cpp`, `TestCoil.cpp`, `TestDisguise.cpp`, `TestDrain.cpp`, `TestDrone.cpp`, `TestEject.cpp`, `TestFortress.cpp`, `TestGarrison.cpp`, `TestGattling.cpp`, `TestHeld.cpp`, `TestIfv.cpp`, `TestIvan.cpp`, `TestMagnetron.cpp`, `TestMind.cpp`, `TestPrism.cpp`, `TestRobot.cpp`, `TestShroud.cpp`, `TestSpy.cpp`; `TestScene.h` is what they share |

## Network layer (`mod/engine/net/`)

The game talks to other PCs through Windows sockets; our `wsock32.dll` sits in between (built by `scripts/build-net.ps1`).

| File | What it does |
|---|---|
| `yrqolnet.c` | The DLL itself: the game's IPX (LAN) sockets carried as UDP, and the hand-off to the online transport |
| `zt.c`, `zt.h` | Online transport over ZeroTier (libzt), with invite codes |
| `ztid.cpp` | Friend keys, made from both players' ZeroTier identities |
| `savexfer.c`, `savexfer.h` | A save game travels between the PCs of a running match (for rejoin) |
| `mapxfer.c`, `mapxfer.h` | A custom map or mode pack travels from a room's host to a player who lacks it, and is checked before it is kept |
| `packxfer.c`, `packxfer.h` | A terrain pack travels from a room's host to a player who lacks it: pulled in chunks, resumable, checked before it is kept |
| `wsock32.def` | The DLL's exports |

## Display layer (`src/ddraw/`)

Borderless fullscreen by default, Alt+Enter for a resizable window, menus kept scaled with clicks landing on the right controls, plus the frame capture the tests use. It started from cnc-ddraw and is our own source now: edit it there, `scripts/build-cnc-ddraw.ps1` builds it. Our changes are spread over cnc-ddraw's files (`src/dd.c`, `src/wndproc.c`, `src/mouse.c`, `src/screenshot.c`, ...); settings are in [`mod/overlays/ddraw.ini`](../mod/overlays/ddraw.ini). One file is ours alone: `src/hookplace.c` loads the hook DLLs (`Phobos.dll`) and places their hooks before the game starts, the default launch since 0.3.0 (`Play.cmd` sets `BATTLELAB_HOOK_DLLS`; its header comment explains how a placed hook behaves; each start writes `debug\hookplace.txt`).

## Installer and launcher

| File | What it does |
|---|---|
| `mod/installer/installer.c` | `Battle Lab Setup.exe`: finds the game, makes a new Battle Lab folder with a copy of it, runs the install step; also Repair and Uninstall |
| `scripts/install_apply.py` | The install step: merges our INI keys and default hotkeys into the player's files (keep it in step with `setup.ps1`'s Merge-Ini / Add-DefaultHotkeys) |
| `mod/launcher/launcher.c` | `Battle Lab.exe`: Play, updates from GitHub releases (signature-checked), Settings, links |
| `mod/launcher/skin.h` | The look the launcher and the setup share |
| `mod/launcher/skinbox.h` | Their message box, in that look (in place of Windows' `MessageBoxW`) |
| `mod/launcher/safefile.h` | Safe temporary folders for downloads, shared by launcher and setup |
| `mod/launcher/mapcheck.h`, `modecheck.h` | Is a file someone sent a map, or a mode pack, that is safe to hand to the game? Used by the launcher's Import, the game and the room download |
| `mod/launcher/mapcache.h`, `mapname.h` | The check's answers kept, so each map is checked once; the map file names a room can send |
| `mod/launcher/zipread.h`, `inflate.h` | Reading a zip someone sent, and the unpacking both programs use |
| `mod/launcher/terrainpack.h` | Knows the one version of the Terrain Expansion that Battle Lab takes |
| `mod/launcher/packread.h` | Reads any terrain pack: how many tiles each theater has with it, what in it is terrain, and whether it is damaged |
| `mod/launcher/packstore.h` | Where the player's terrain packs are kept (Custom Maps\Terrain Packs\<id>), a pack's id from its files, and the player's order of them |
| `mod/launcher/stockfiles.h`, `stocknames.h` | What the unmodified game has: its files, and its units and buildings (made by `scripts/stock-names.py`) |
| `mod/launcher/release-pubkey.h` | The public half of the release signing key |
| `mod/launcher/lang.h`, `scripts/launcher-lang.py` | The launcher's and the setup's texts in the game's languages (from `mod/lang/launcher/*.json`) |
| `scripts/build-installer.ps1`, `build-launcher.ps1`, `package-release.ps1`, `release-key.ps1` | Build, package and sign a release |
| `mod/icon/battlelab-icon.js`, `scripts/build-icon.py` | The launcher's logo, drawn in code |
| `mod/linux/install.sh`, `mod/linux/play.sh` | Linux: a test install under Wine, and the launch that makes our `ddraw.dll` and `wsock32.dll` win over Wine's own |

## Developer scripts (`scripts/`)

| Group | Files |
|---|---|
| Set up a dev copy | `setup.ps1` (fetch, install, apply), `mix.py` (reads the game's MIX archives), `makeart.py` (our sidebar art), `pick-resolution.ps1`, `copy-held.ps1` (copies a file that may still be in use), `steam-guard.ps1` (refuses any write into the Steam install) |
| Build | `build-phobos.ps1`, `build-cnc-ddraw.ps1`, `build-net.ps1`, `build-gamerec.ps1`, `chatfilter-words.py`, `menu-lang.py`, `skin-gen.ps1`, `ddraw-default-ini.py` (the default ddraw.ini out of the display source), `built-from.py` (notes which sources a build was made from), `neutral-drive.ps1` (builds run from a spare drive letter, so this PC's folder names stay out of the DLLs) |
| Run | `skirmish.ps1` (straight into a skirmish from `mod/spawn/*.ini`) |
| Release | `bump-version.py`, `package-release.ps1` (release builds are made from the development copy only), `package-files.py` (compares the package's files with the last release's) |
| Diagnostics | `perfsample.py`, `perf-summary.py`, `threaddump.py`, `syhooks.py`, `dlgdump.py`, `wavscan.py`, `imgshift.py`, `minidump-read.py` (reads a crash dump without a debugger), `threadaffinity.py` (which cores each game thread may use) |
| Network checks | `bridge_fresh.py` (refuses a stand-in network program older than its sources) |
| Website media | `make-loop.py`, `make-window-loop.py`, `make-rallypoint-loop.py`, `make-colors-pair.py`, `make-launcher-pictures.py`, `make-own-maps.py` (our own two maps and game mode, for the pictures of custom maps and modes) and `game-language.ps1` (the game in another language for the pictures and loops) |

## Website and Discord app (`site/`)

- `site/build.py` turns `site/src/site.html` into the pages in `public/`; `src/i18n/translate.js` swaps in a language's texts while a translated page is built. Around a deploy: `deploy_check.py` (no preview build goes live), `stamp.py` (the commit a deploy was made from), `indexnow.py` (tells search engines), `make-webp.py` (the WebP copies of the pictures).
- `site/rallypoint/` is the Rally Point Discord app: `src/index.js` (a Cloudflare Worker: Join buttons for Room Codes and the join page), `test.mjs` (its offline checks), `register-commands.py`.

## Test tools

- `tools/netpeer/netpeer.py`: a stand-in second player for one-PC multiplayer tests; `ztbridge.c` carries it over ZeroTier.
- `tools/gamerec/gamerec.cpp`: records one process's sound, for tests that listen.
- `tools/ztproto/`, `tools/netpeer/ztspoof.c`: research prototypes kept for reference; not shipped.
- The test scripts and the programs that run them are part of the development copy only; the public copy leaves them out.

## Where to start a review

1. A feature as the player sees it: find its INI key or menu text in [`mod/files/uimd.ini`](../mod/files/uimd.ini) or the [changelog](../CHANGELOG.md), then its file in the table above.
2. The engine code: build `src/phobos` once, open `src/QoL/QoL.h` (the shared declarations), then the feature's file. Each `DEFINE_HOOK` is a point where the game's code calls ours.
3. Online play end to end: `FriendsHub.cpp` (the menus), `mod/engine/net/yrqolnet.c` and `zt.c` (the wire), then `Reconnect.cpp` and `NetRejoin.cpp` (drops and rejoins).
4. What reaches a player's PC: `installer.c`, `install_apply.py`, `launcher.c`, and the update check in `launcher.c`.
