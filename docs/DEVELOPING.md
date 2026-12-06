# Developing Battle Lab

How to build Battle Lab from source, run it from a dev copy and test it. Players don't need any of this: see the [README](../README.md).

Your Steam install is only read. The mod runs from a separate dev copy (default `E:\Games\Battle Lab\Game`; pass `-DevDir` to the scripts to use another folder).

## Stack (pinned in `tools/manifest.json`)

| Tool | Version | Role |
|---|---|---|
| [Phobos](https://github.com/Phobos-developers/Phobos) | v0.5-alpha2 + our patch | Open-source engine extension; most of the QoL comes from here |
| [SyringeEx](https://github.com/Phobos-developers/Syringe) | v0.1.0.4 | Loads Phobos into the game. Used instead of the Syringe bundled with Phobos, which Windows Defender flags as `HackTool:Win32/DllInject!MTB` |
| [Ares](https://launchpad.net/ares) | 3.0p1 | Base extension Phobos assumes is present. Loads on the Steam exe because SyringeEx skips Ares' version handshake |
| [cnc-ddraw](https://github.com/FunkyFr3sh/cnc-ddraw) | v7.1.0.0 + our patch | Display layer: borderless fullscreen, Alt+Enter for a resizable window. Our build keeps YR's menus scaled with working clicks |
| DDrawCompat (ships with Steam) | — | Fallback display wrapper (`setup.ps1 -UseDDrawCompat`): borderless only |
| [libzt](https://github.com/zerotier/libzt) | pinned commit | ZeroTier, linked into our `wsock32.dll` for online play |
| [yrpp-spawner](https://github.com/CnCNet/yrpp-spawner) | v0.0.0.17 | `scripts/skirmish.ps1` uses it to start a skirmish straight from `mod/spawn/skirmish.ini` (dev and tests only; not shipped) |
| [World-Altering Editor](https://github.com/CnCNet/WorldAlteringEditor) | v1.9.8 | Map editor (not shipped) |

**Steam exe compatibility:** the Steam `gamemd.exe` has the same link timestamp (`0x3BDF544E`) and entry point (`0x7CD80F`) as YR 1.001. Only its resources are larger. Phobos hooks by code address, so it works. `setup.ps1` checks this.

## Layout

The short list is below. For every source file grouped by feature, how the parts fit together and how to read the engine patches, see [CODE-MAP.md](CODE-MAP.md).

```
tools/manifest.json   pinned tool versions      tools/lock.json  SHA-256 of what was downloaded
scripts/setup.ps1     fetch / install / apply   downloads/       fetched tools (git-ignored)
scripts/mix.py        read-only MIX archive tool (list / find / extract, encrypted headers supported)
mod/files/            copied into the game as-is (uimd.ini, presets, licences, icon)
mod/overlays/         INI keys merged into the game's INIs (RA2MD, ddraw, rulesmd); KeyboardMD = default hotkeys
mod/base/             vanilla INIs extracted from your game by mix.py on first -Apply (git-ignored)
mod/spawn/            skirmish setups for the spawner (sandbox = allied AI, used by tests)
mod/engine/           our patches: phobos-qol.patch (engine), cnc-ddraw-qol.patch (display); net/ (online layer)
mod/installer/        the player installer (Win32)
scripts/skirmish.ps1  launch straight into a skirmish
scripts/yrbot.py      test driver: mouse/keyboard input; screenshots come from the game's own frame buffer
scripts/run-tests.ps1 runs tests/*.yrt, one fresh game each -> tests/out/<time>/report.md
docs/QOL-PLAN.md      feature roadmap
docs/GAME-MECHANICS.md how the game works, what the mod changes, hotkeys
docs/ENGINE-NOTES.md  engine, display, installer and performance notes
docs/MULTIPLAYER-ONLINE.md  online play: design of record and implementation notes
```

## Build and run

```powershell
pwsh scripts/setup.ps1 -Fetch -Install    # once: downloads tools, builds the dev copy (E:\Games\Battle Lab\Game)
pwsh scripts/build-phobos.ps1             # our Phobos build (needs VS 2022 Build Tools)
pwsh scripts/build-cnc-ddraw.ps1          # our cnc-ddraw build
pwsh scripts/setup.ps1 -Apply             # after building or editing anything in mod/
& "E:\Games\Battle Lab\Game\Battle Lab.exe"     # launch to the main menu (Play.cmd works too, with a console window)
pwsh scripts/skirmish.ps1                 # skip the menus: straight into the test skirmish
```

- Engine code lives in `src/phobos` (cloned by `build-phobos.ps1`, git-ignored). Edit there, then `build-phobos.ps1 -ExportPatch` to save it into `mod/engine/phobos-qol.patch`. The same goes for `src/cnc-ddraw` and `build-cnc-ddraw.ps1`.
- Game arguments go through SyringeEx as `--args="..."`, which `Play.cmd` and the launcher do for you. `Play.cmd` passes Phobos's `-HideVersionWarning` so its test-build banner stays off.
- The Phobos log and crash dumps go to `debug\` in the game folder. The crash dialog's **Save Report** packs one crash's files (report, minidump, debug.log, the mod's settings) into `debug\YRQoL-crash-<time>.zip`.
- `setup.ps1 -Apply` adds a Windows Firewall allow rule for the dev copy's `gamemd.exe` (one admin confirmation) when none exists; `-NoFirewall` skips it.
- LAN uses our network layer too. If it ever breaks LAN, `setup.ps1 -Apply -UseIpxemu` goes back to Steam's IPX emulation.
- The look: Phobos's extra on-screen numbers (HP, power, miners, income, clock) stay off, on purpose.

## Player installer

```powershell
pwsh scripts/build-installer.ps1          # the setup program itself
pwsh scripts/build-net.ps1                # the online layer (wsock32.dll), if not built yet
pwsh scripts/package-release.ps1          # -> dist/BattleLab-Setup.exe (~27 MB) + .sha256 + .sig (signed with the CNG key BattleLabRelease)
```

The installer holds only Battle Lab's files, the third-party tools it runs on and a private Python for the install step: no game file, test, doc or yrbot. It finds Yuri's Revenge (Steam libraries, EA app / Origin, CD registry keys and folders) or asks for the folder, copies the game into a new `Battle Lab` folder, builds the INIs and art from the player's own MIX files (`scripts/install_apply.py` with mix.py / makeart.py), applies the chosen controls preset (`mod/files/QoLPresets.ini`) and makes shortcuts. It needs no admin rights; the setup itself then adds one Windows Firewall rule behind one admin confirmation (ENGINE-NOTES "Installer and icon"). Check the install step alone: `python -I scripts/install_apply.py selftest`, `... check --game DIR`.

**Before a public release:** set `release.sourceUrl` in `tools/manifest.json` (the GPL needs the source address in the shipped licences file), add the version's entry to [CHANGELOG.md](../CHANGELOG.md), bump `mod/VERSION`, then tag the release `v` + `mod/VERSION` and upload `BattleLab-Setup.exe`, its `.sha256` and its `.sig` under those exact names. The `.sig` can only be made on the PC that holds the release key (`pwsh scripts/release-key.ps1 -Check`; [ENGINE-NOTES.md](ENGINE-NOTES.md) "Launcher", Release signing); launchers refuse an update without it.

## GitHub repository settings (once, when the repo is created)

The maintainer's decision (2026-11-24): bug reports and ideas from everyone, code only from approved collaborators. [CONTRIBUTING.md](../CONTRIBUTING.md) says the same to visitors.

- **Settings › General › Features:** keep **Issues** on (the bug and idea forms are in `.github/ISSUE_TEMPLATE`). Set **Pull requests** to collaborators only (GitHub's pull request access setting, added 2026-02).
- **Settings › Collaborators:** add someone only after they've helped through issues and you've agreed to it.
- Forks can't be turned off on a public repo; the GPL allows them anyway.
- After the first push, open "New issue" once to check that GitHub accepts both forms, and check what the Contributors list shows.

## Tests

```powershell
pwsh scripts/run-tests.ps1                # all tests (takes over mouse + keyboard; -Background uses virtual input)
& scripts/run-tests.ps1 -Changed          # only the areas your uncommitted changes touch, plus a smoke test
& scripts/run-tests.ps1 -Only '08'        # one test; -Smoke, -Area scroll
```

Everything about tests is in [tests/README.md](../tests/README.md). Read [GAME-MECHANICS.md](GAME-MECHANICS.md) before writing one.

## Working on the project

The project's day-to-day rules live in the maintainer's working notes (not in this repository). Most of the development is done with Claude, but the rules apply to everyone: the Steam install is read-only, no game assets in the repo, and new downloads get pinned in the manifest with a hash.
