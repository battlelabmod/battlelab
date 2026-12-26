# Battle Lab: Yuri's Revenge

> **Unofficial fan project.** EA has not endorsed and does not support this product. Battle Lab contains no game files: you need your own copy of Command & Conquer: Red Alert 2 – Yuri's Revenge.

Battle Lab adds modern RTS conveniences to Command & Conquer: Yuri's Revenge without changing the gameplay balance. The game keeps the look it had back then; it just gets easier to control. You get smoother scrolling, sharper display options, more hotkeys, smarter selection, a settings page for all of it, and online play with friends using a code, with no server and no account.

## Download and install

1. Download **BattleLab-Setup.exe** from the [latest release](../../releases/latest).
2. Run it. It finds your Yuri's Revenge (Steam, EA app / Origin or CD install) or asks where it is.
3. Pick a controls preset (Classic, Hybrid or Modern; you can change everything later) and click through.

Setup copies the game into a new `Battle Lab` folder (`%USERPROFILE%\Games\Battle Lab` by default). Your original install is only read, never changed. Setup makes desktop and Start menu shortcuts. It needs no admin rights; at the end Windows asks once to let friends reach your games through its firewall, and you can say No.

**You need** Windows and your own copy of Yuri's Revenge, version 1.001 (the Steam and EA app versions are). Battle Lab contains no game files.

**"Windows protected your PC"?** Setup isn't code-signed yet, so SmartScreen may warn you. Click **More info**, then **Run anyway**. To check the download, compare its SHA-256 (`Get-FileHash BattleLab-Setup.exe` in PowerShell) with the `.sha256` file on the release page.

**Update, repair or uninstall:** run a newer Setup to update. To repair or uninstall, use Windows Settings › Apps › Battle Lab, or `Repair or Uninstall.exe` in your Battle Lab folder.

## What it adds

**Display**
- Borderless fullscreen (cnc-ddraw), at a game resolution Battle Lab picks to scale sharply to your monitor without a tiny HUD (on a 4K screen, 1920x1080 doubled). **Alt+Enter** switches to a resizable window and back, and the window's size and position are remembered. The picture stays crisp at exact multiples and is scaled smoothly at any other size.
- Change the screen resolution in the middle of a match (QoL Settings › Screen).
- G-Sync works in borderless mode once you turn on "Enable G-SYNC for windowed and full screen mode" in the NVIDIA Control Panel (cnc-ddraw).

**Controls**
- **Smooth scrolling:** the camera glides instead of jumping, redrawn up to 240 times a second, in LAN and online matches too (game speed is unchanged).
- **Middle mouse drag** pans the map.
- **Double-click a unit** to select every unit of that type nearby. To deploy with the mouse, wait a moment after selecting the unit, then click it (the deploy cursor shows); **D** works at any time and for groups.
- **Esc goes back** in every menu.
- Box selection skips your miners when anything else is in the box (a Phobos setting, set up by Battle Lab).
- **Shift+click an infantry or vehicle cameo** queues 5 (structures build one at a time, as in the original game).
- Attack-move works with mixed groups that include unarmed units (Phobos).

**Information, without number overlays**
- Progress bars on the sidebar tabs while a factory is building (Phobos; Battle Lab draws the bars and turns them on).
- Bigger passenger and ore pips, readable at 4K.
- Optional health bars on damaged units, and colour-blind friendly player colours.

**Settings**
- A **QoL Settings** page under Options and in the in-game menu (Game Controls) turns each feature on or off. The in-game menu also has the main menu's options, key bindings included.
- A new **Keyboard** page to find and rebind commands.

Every change, version by version, is in the [changelog](CHANGELOG.md).

## New hotkeys

- **I:** next idle harvester (a Phobos command). **Shift+I:** next idle factory.
- **V:** attack-move, Tiberium Wars style: the cursor turns into the attack-move cursor until your next click.
- **Tab / Shift+Tab:** cycle through the unit types / single units in your selection (Phobos).
- **Ctrl+A:** select your army: every combat unit you own on the map, leaving out miners, MCVs, engineers and spies.
- **Ctrl+W:** show or hide the superweapon bar (Phobos's bar, on by default in Battle Lab).
- **Shift+C:** select captured units (a Phobos command).
- **Sidebar Slot 1–10:** no default keys; bind them to click cameo slots from the keyboard.
- **Ctrl+S / Ctrl+L** (quicksave / quickload) are turned off for now.

Change them in Options › Keyboard. Setup never overwrites keys you've already bound.

## Playing online with friends

No server, no account: on the main menu, **Multiplayer** opens the Friends hub.

- **Host Game** opens your game room and gives you a **Room Code** (`XXXX-XXXX-XXXX`). Friends click **Join with Room Code** and paste it. The code is hidden on screen until you click **Show**, so streams don't leak it; **Copy** works while it's hidden.
- **Add Friend** with their 13-character **Friend Code** (`XXXX-XXXX-XXXXX`; both of you have to accept). After that you see when friends are online or hosting, and can join their game from the list.
- **Everyone needs the same Battle Lab version.** A friend on a different version, or with changed game files, is told what differs and can't join, so you never get a desync.
- **Privacy:**
  - **Room Codes are fine to share**, even publicly (for example in the Discord's looking-for-game channel). In an open room, anyone who isn't on your friends list waits until you click **Allow** or **Deny**. Every Host Game gives a new code, and **New code** retires the old one. A room can also be friends only.
  - **An Open room's Room Code doesn't give away who you are.** The room runs under its own short-lived ID, so the code doesn't lead back to you; people in the room learn your Friend Code only if you become friends. A Friends only room uses your own ID: anyone with its code can work out your player ID and see when your game is online, but only friends get in. Only your Friend Code lets someone send you a friend request: its last 5 characters are private and are never in a Room Code. The game hides codes until you click **Show**.
  - **Your Friend Code never changes.** Give it to people you want on your friends list.
  - Codes never go into chat, logs or crash reports, and they stay hidden on screen until you click **Show**. Like any online game, PCs that connect directly can see each other's internet address.
- **Firewall:** Setup allows the game through Windows Firewall, with one admin confirmation. If you said No there, Windows asks the first time you play online: click **Allow**. If you don't, the game can usually still connect, but maybe through a slower relay.
- **LAN** is still on the main menu and works as before.

Under the hood this is ZeroTier, built into the game; every packet is signed with the code.

## Streaming and recording

Battle Lab runs in a borderless window, never exclusive fullscreen, so OBS and Discord can see it and Alt+Tab is instant.

- **OBS:** add a **Game Capture** source, mode "Capture specific window", window `[gamemd.exe]: Yuri's Revenge`. It shows the menus and the battlefield, and keeps the picture when you switch window mode with **Alt+Enter**. **Window Capture** (method "Windows 10 (1903 and up)") works the same, if you prefer it.
- **Game sound only:** add an **Application Audio Capture** source for the same window, and mute Desktop Audio if you don't want other sounds on stream. The game is silent while it isn't the window in front, so the stream goes quiet while you Alt+Tab away.
- **Discord:** Discord recognises the game as "Command & Conquer: Red Alert 2 and Yuri's Revenge": use **Go Live** and pick it. It shows the game, also after **Alt+Enter**. Discord's in-game overlay works with Battle Lab, but you don't need it to stream.
- **Room Codes stay hidden** on screen until you click **Show** (see above), so you can host with friends on stream.

## Community

Join the Battle Lab Discord to find players, ask questions and hear about new releases: https://discord.gg/TG6HVXkEpw (also the **Discord** button in the launcher).

## Problems

If the game crashes, click **Save Report** in the crash dialog. It packs that crash's files into one zip (shown in Explorer) and leaves out your codes. [Open an issue](../../issues/new/choose) and attach it.

## Built on

Battle Lab is built on these community projects. Their authors did the heavy lifting.

- [Phobos](https://github.com/Phobos-developers/Phobos): the engine extension most features build on, including the superweapon bar, the sidebar tab progress, cycle selection, the crash dialog and several hotkeys
- [Ares](https://launchpad.net/ares): the base engine extension Battle Lab ran on up to version 0.2.x. This product includes software developed by the Ares Contributors.
- [SyringeEx](https://github.com/Phobos-developers/Syringe): loaded them into the game up to version 0.2.x
- [cnc-ddraw](https://github.com/FunkyFr3sh/cnc-ddraw): the display layer
- [libzt / ZeroTier](https://github.com/zerotier/libzt): the online network layer

Battle Lab is not made by, affiliated with or endorsed by Electronic Arts or the projects above.

## Licence

Battle Lab is free software under the [GNU GPL version 3](LICENSE). The licences of everything it ships with are in `Battle Lab third-party licenses.txt` in your game folder.

## How this was made

Battle Lab is built with AI help. Most of the code, tests and docs were written by Anthropic's Claude (through Claude Code) working from my design and direction, then tested in the game. Commits it wrote carry a `Co-Authored-By: Claude` line, and `CLAUDE.md` holds the project notes it works from. The engine work builds on Phobos, cnc-ddraw and the other community projects listed above, whose authors did the heavy lifting.

## For developers

Building the mod, the dev setup, tests and project layout: [docs/DEVELOPING.md](docs/DEVELOPING.md). How to report bugs or contribute: [CONTRIBUTING.md](CONTRIBUTING.md).
