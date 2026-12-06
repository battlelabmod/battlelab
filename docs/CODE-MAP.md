# Code map: a reviewer's guide to Battle Lab

Where each part of Battle Lab lives, how the parts fit together, and how to read the code that is stored as patches. For building and running, see [DEVELOPING.md](DEVELOPING.md); for what the game does, [GAME-MECHANICS.md](GAME-MECHANICS.md).

## Things to know before reading

- **Most of the engine code is in a patch, not in a source tree.** Our C++ for the game lives in [`mod/engine/phobos-qol.patch`](../mod/engine/phobos-qol.patch) (about 30,000 lines, 76 files) on top of Phobos v0.5-alpha2. The display code is in [`mod/engine/cnc-ddraw-qol.patch`](../mod/engine/cnc-ddraw-qol.patch) on cnc-ddraw v7.1.0.0. To read them as files, run `pwsh scripts/build-phobos.ps1` (or `build-cnc-ddraw.ps1`): it clones the upstream project into `src/phobos` (or `src/cnc-ddraw`) and applies the patch. Our own files are then `src/phobos/src/QoL/*`; everything else in the patch is a small change to an existing Phobos file. In the patch itself, search for `+++ b/src/QoL/<File>.cpp` to jump to a file.
- **The game is changed by hooks.** `DEFINE_HOOK(address, name, size)` in the engine code means: when the game reaches this code address, run our function first. The addresses are those of the game's own `gamemd.exe` (YR 1.001; the Steam exe has the same code). A reviewer can read each hook as "at this point in the game's code, also do this". Phobos and Syringe/SyringeEx make it work: [DEVELOPING.md](DEVELOPING.md) "Stack".
- **Settings are INI keys.** Most features are switched by keys in `uimd.ini [QoL]` (defaults, shipped from [`mod/files/uimd.ini`](../mod/files/uimd.ini)) and `RA2MD.INI [QoL]` (the player's choices, written by the QoL Settings page). Game data changes go in [`mod/overlays/`](../mod/overlays/), merged key by key into the game's own INIs.
- **"board ..." in comments.** Most file headers name the ticket the code was written for (`board mp-zt-codebox`, `board 8lly67sw0493i0cah3gn`). Those tickets are on the maintainer's private board; the comment around the name says what the ticket asked for, so you can skip the id. When a design document is named (`docs/MULTIPLAYER-ONLINE.md "Input delay"`), that document is public and holds the reasoning.
- **Every source file starts with a header comment** that says what the file is for. Read that first; this map only groups the files.

## The parts at a glance

```
 Player's PC                                   Our code
 ───────────                                   ────────
 Battle Lab Setup.exe  ── installs ──────────  mod/installer/installer.c + scripts/install_apply.py
 Battle Lab.exe        ── Play, updates ─────  mod/launcher/launcher.c (skin.h, safefile.h shared with the setup)
   └─ Syringe/SyringeEx starts gamemd.exe and loads:
        Ares.dll     (third party, unchanged)
        Phobos.dll   ── game features ───────  mod/engine/phobos-qol.patch  (src/QoL/*)
   gamemd.exe also loads, by file name:
        ddraw.dll    ── display, window ─────  mod/engine/cnc-ddraw-qol.patch
        wsock32.dll  ── LAN + online ────────  mod/engine/net/*.c  (ZeroTier via libzt)
   INI files         ── settings, balance ───  mod/files/, mod/overlays/
```

## Game features (Phobos patch, `src/QoL/`)

The shared declarations are in `QoL.h`; `QoL.cpp` holds the idle-factory readout, the HUD text, the commands that need no file of their own (Next Idle Factory, Attack Move to Cursor, Sidebar Slot 1-10), the colorblind palette and the fast exit. Phobos's command list (`src/Commands/Commands.cpp`) registers our hotkey commands.

| Area | Files |
|---|---|
| Camera and scrolling | `SmoothScroll.cpp`, `ScrollSpeed.cpp` (edge-scroll speed independent of game speed), `Zoom.cpp`, `ScrollDiag.cpp` (developer log) |
| Controls and selection | `BuildMode.cpp` ("Modern" grid controls), `ShiftQueue.cpp` (Shift+click queues orders; design in [SHIFTQUEUE-DESIGN.md](SHIFTQUEUE-DESIGN.md)), `GroupDoubleClick.cpp`, `src/Commands/CycleTypeSelection.cpp` and `CycleSelection.cpp` (backported from a newer Phobos), `src/Commands/SelectCaptured.cpp` |
| HUD | `GroupBar.cpp` (control-group bar), `HudScale.cpp`, `MessageHistory.cpp`, `DefenseRange.cpp`, `UiAnimSpeed.cpp`, `BuildingAnimSpeed.cpp` |
| Menus | `SettingsMenu.cpp` (QoL Settings page), `KeyboardMenu.cpp` (Keyboard page), `MenuKit.h` (the pieces both pages share), `MainMenu.cpp`, `EscapeBack.cpp` (Esc = back), `MenuDpi.cpp`, `FactionTheme.cpp`, `CustomizeBattle.cpp`, `GameSpeedLabel.cpp`, `Lang.cpp` (our menu texts in the game's language; the table is `Lang.g.h`, made by `scripts/menu-lang.py` from `mod/lang/*.json`) |
| Skirmish setup | `SkirmishObserver.cpp`, `SkirmishStartSpots.cpp` |
| Saves | `QuickLoad.cpp` (Ctrl+L), `src/Commands/QuickSave.cpp` |
| Sound | `RA2Music.cpp` (Red Alert 2's soundtrack) |
| Multiplayer hub and rooms | `FriendsHub.cpp` (the Multiplayer hub: friends, Room Codes, invites), `RoomReady.cpp`, `NetObserver.cpp`, `ChatFilter.cpp` (its word list is `ChatFilterWords.g.h`, made by `scripts/chatfilter-words.py`) |
| Multiplayer match | `Reconnect.cpp` (a drop pauses the match; Drop after a wait), `NetRejoin.cpp` (rejoin after a crash), `NetTiming.cpp` (input delay), `NetNotice.cpp` (messages from the network layer), `ModVersion.cpp` (version check between players; the version is `Version.g.h`, made from `mod/VERSION`), `NetMapBlock.cpp` (a joiner never takes a map file from the host) |
| Crash reports | `CrashReport.cpp`, plus changes to `src/Misc/ExceptionHandler.*` (the crash dialog's Save Report) |
| Developer and test support | `EvaLog.cpp` (test log of EVA lines), `PerfDiag.cpp` (frame-time log). Both are off unless a test switch is set |

Design of record for everything multiplayer: [MULTIPLAYER-ONLINE.md](MULTIPLAYER-ONLINE.md); one line per feature on how it behaves in a network match: [MULTIPLAYER.md](MULTIPLAYER.md). Engine techniques (hooks, menus, display, performance): [ENGINE-NOTES.md](ENGINE-NOTES.md).

## Network layer (`mod/engine/net/`)

The game talks to other PCs through Windows sockets; our `wsock32.dll` sits in between (built by `scripts/build-net.ps1`).

| File | What it does |
|---|---|
| `yrqolnet.c` | The DLL itself: the game's IPX (LAN) sockets carried as UDP, and the hand-off to the online transport |
| `zt.c`, `zt.h` | Online transport over ZeroTier (libzt), with invite codes |
| `ztid.cpp` | Friend keys, made from both players' ZeroTier identities |
| `savexfer.c`, `savexfer.h` | A save game travels between the PCs of a running match (for rejoin) |
| `wsock32.def` | The DLL's exports |

## Display layer (cnc-ddraw patch)

Borderless fullscreen by default, Alt+Enter for a resizable window, menus kept scaled with clicks landing on the right controls, plus the frame capture the tests use. The changes are spread over cnc-ddraw's own files (`src/dd.c`, `src/wndproc.c`, `src/mouse.c`, `src/screenshot.c`, ...); settings are in [`mod/overlays/ddraw.ini`](../mod/overlays/ddraw.ini). Background: [ENGINE-NOTES.md](ENGINE-NOTES.md) "Menus and dialogs".

## Installer and launcher

| File | What it does |
|---|---|
| `mod/installer/installer.c` | `Battle Lab Setup.exe`: finds the game, makes a new Battle Lab folder with a copy of it, runs the install step; also Repair and Uninstall |
| `scripts/install_apply.py` | The install step: merges our INI keys and default hotkeys into the player's files (keep it in step with `setup.ps1`'s Merge-Ini / Add-DefaultHotkeys) |
| `mod/launcher/launcher.c` | `Battle Lab.exe`: Play, updates from GitHub releases (signature-checked), Settings, links |
| `mod/launcher/skin.h` | The look the launcher and the setup share |
| `mod/launcher/safefile.h` | Safe temporary folders for downloads, shared by launcher and setup |
| `mod/launcher/release-pubkey.h` | The public half of the release signing key |
| `mod/launcher/lang.h`, `scripts/launcher-lang.py` | The launcher's and the setup's texts in the game's languages (from `mod/lang/launcher/*.json`) |
| `scripts/build-installer.ps1`, `build-launcher.ps1`, `package-release.ps1`, `release-key.ps1` | Build, package and sign a release |
| `mod/icon/battlelab-icon.js`, `scripts/build-icon.py` | The launcher's logo, drawn in code |

## Developer scripts (`scripts/`)

| Group | Files |
|---|---|
| Set up a dev copy | `setup.ps1` (fetch, install, apply), `mix.py` (reads the game's MIX archives), `makeart.py` (our sidebar art), `pick-resolution.ps1` |
| Build | `build-phobos.ps1`, `build-cnc-ddraw.ps1`, `build-net.ps1`, `build-gamerec.ps1`, `chatfilter-words.py`, `menu-lang.py`, `skin-gen.ps1`, `neutral-drive.ps1` (builds run from a spare drive letter, so this PC's folder names stay out of the DLLs) |
| Run | `skirmish.ps1` (straight into a skirmish from `mod/spawn/*.ini`) |
| Release | `bump-version.py` ([VERSIONING.md](VERSIONING.md)), `package-release.ps1`, `package-linux.ps1`, `discord-release.py`, `patreon-release.py`, `public-snapshot.py` |
| Diagnostics | `perfsample.py`, `perf-summary.py`, `threaddump.py`, `syhooks.py`, `dlgdump.py`, `wavscan.py`, `imgshift.py`, `check-removed-checks.py` (commit hook: a commit that drops test checks must say why; its offline check is `check-removed-checks-check.py`) |
| Player reports | `report-form.py`, `report-reader-guard.py` (a player's report is read by a locked-down reader that can only fill in a form) |
| Website media | `make-loop.py`, `make-window-loop.py`, `make-rallypoint-loop.py`, `make-colors-pair.py`, `make-launcher-pictures.py`, `record-lang-loops.ps1` and `game-language.ps1` (the game in another language for the pictures and loops) |

## Website and Discord app (`site/`)

- `site/build.py` turns `site/src/site.html` into the pages in `public/` ([WEBSITE.md](WEBSITE.md)); `src/i18n/translate.js` swaps in a language's texts while a translated page is built. Around a deploy: `deploy_check.py` (no preview build goes live), `stamp.py` (the commit a deploy was made from), `indexnow.py` (tells search engines), `make-webp.py` (the WebP copies of the pictures).
- `site/rallypoint/` is the Rally Point Discord app: `src/index.js` (a Cloudflare Worker: Join buttons for Room Codes and the join page), `test.mjs` (its offline checks), `register-commands.py`.

## Test tools

- `tools/netpeer/netpeer.py`: a stand-in second player for one-PC multiplayer tests; `ztbridge.c` carries it over ZeroTier.
- `tools/gamerec/gamerec.cpp`: records one process's sound, for tests that listen.
- `tools/ztproto/`, `tools/netpeer/ztspoof.c`: research prototypes kept for reference; not shipped.
- The test scripts and their driver (`tests/`, `scripts/run-tests.ps1`, `scripts/yrbot.py`) are part of the development copy only; the public copy leaves them out.

## Where to start a review

1. A feature as the player sees it: find its INI key or menu text in [GAME-MECHANICS.md](GAME-MECHANICS.md) or [QOL-PLAN.md](QOL-PLAN.md), then its file in the table above.
2. The engine code: build `src/phobos` once, open `src/QoL/QoL.h` (the shared declarations), then the feature's file. Each `DEFINE_HOOK` is a point where the game's code calls ours.
3. Online play end to end: [MULTIPLAYER-ONLINE.md](MULTIPLAYER-ONLINE.md), then `FriendsHub.cpp` (the menus), `mod/engine/net/yrqolnet.c` and `zt.c` (the wire), then `Reconnect.cpp` and `NetRejoin.cpp` (drops and rejoins).
4. What reaches a player's PC: `installer.c`, `install_apply.py`, `launcher.c`, and the update check in `launcher.c`.
