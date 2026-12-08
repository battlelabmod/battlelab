# Changelog

What changed in each Battle Lab release, for players. Online play needs everyone on the same version.

## 0.2.1 (2026-12-08)

### Fixed
- Multiplayer hub: double-clicking a friend who is hosting now joins their game with a real mouse too. Before, it only made the click sound.

## 0.2.0 (2026-12-07)

### Online
- Multiplayer hub: double-click a friend who is hosting to join their game (Join Friend still works too).

### Install
- Setup: the page that asks where to install now shows the free space on each of your drives, and marks a drive with less than the 2 GB Battle Lab needs.

### Fixed
- Join with Room Code and Add Friend: a code copied from Discord or another chat app now pastes. Ctrl+V and Shift+Insert work in the code box, and Paste finds the code inside a whole copied message, even with the invisible characters chat apps add.
- Game rooms and Skirmish: the Host, Join and Skirmish screens open without the game freezing for a few seconds (up to about 30 seconds on slower PCs), so a friend joining your online room is no longer dropped while their room screen opens.
- Setup: Browse opens Windows' folder picker at the folder in the box (or the nearest folder above it that exists), not wherever Windows last was. The Battle Lab folder page now says that Battle Lab goes in its own folder inside the one you pick.
- Rally Point: when it couldn't note a card down, it no longer tells the host to delete the card (only a moderator can delete Rally Point's messages); it says a moderator can.
- Rally Point: an ended /host card is titled "Battle Lab game (ended)", not "Battle Lab game open (ended)", in every language.
- Online matches of three or more: when a host whose game crashed takes the match back, the other players no longer lose each other for a second or two while it does.
- Matches of three or more: when a player comes back after a crash and one of the others stops taking the match being sent (their game hangs), the rest load after about 30 seconds instead of waiting 2.5 minutes; the hung player can then be dropped.
- Game rooms and Skirmish in German, French and Korean: the Game Speed word is no longer cut off. Where the game's word is too wide for its box, a short one shows (German Min., Langs.+, Langs., Schn.+, Max.). In German, "Neben Bauhöfen Verbündeter bauen" on the host's screen now shows in full.

## 0.1.2 (2026-12-06)

### Fixed
- Online rooms: a friend whose game stalls for a while in the room (a slow PC) is no longer dropped after 6 seconds while their PC is still connected; the host now waits up to 30 seconds for their game to answer again.

## 0.1.1 (2026-12-06)

### Fixed
- Online and LAN rooms: a friend whose PC takes a while to open the room after joining is no longer dropped after 6 seconds; the host now waits up to 30 seconds for them.

## 0.1.0 (2026-12-06)

The first public release. Battle Lab is built on Phobos, Ares and cnc-ddraw: where a feature is theirs, the line says so.

### Highlights
- Online play with friends: no server or account. Share a Room Code or Friend Code and play.
- Rejoin after a crash: start the game again and you get your match back.
- Borderless fullscreen at any resolution. Alt+Enter switches to a resizable window.
- Modern controls: smooth scrolling, middle-mouse panning, attack-move and new hotkeys.
- QoL Settings with Classic, Hybrid and Modern presets. Every change can be switched off.

### Display
- Borderless fullscreen (cnc-ddraw) at a resolution Setup picks to scale sharply; Alt+Enter for a resizable, remembered window.
- Change the screen resolution in the middle of a match (QoL Settings › Screen).
- In the resizable window the cursor is held inside the game again after a menu closes mid-match.
- Menus stay scaled with working clicks at any size; G-Sync works in borderless mode (cnc-ddraw).
- Yuri's mini-map box is purple like the rest of his sidebar (the original art had gold strips down its edges).
- Other programs on the PC can no longer make the game record gigabytes of video frames to the Screenshots folder.

### Controls
- Smooth scrolling in every mode, LAN and online matches included; middle-mouse drag to pan.
- Double-click selects a unit type nearby; clicking selected units never deploys them by accident.
- Esc goes back in every menu.
- Box selection skips miners when anything else is in the box (a Phobos setting, set up by Battle Lab).
- Build keys sit in the same places on German and French keyboards, and the icons show the letters printed on your keys.
- On a French keyboard Zoom Out is Ctrl+) by default, next to Zoom In (Ctrl+=): the keyboard has no "-" key of its own.
- Build key letters sit on a small dark plate in the icon's corner, so they read on every icon.
- Build keys in a multiplayer match: Esc pressed right after a build key cancels that build; it used to cancel the one before it, or nothing.
- Build keys stay on after each pick: E, A, A, A queues three, and after placing a building the next one needs no tab key. Esc, a click on the battlefield or selecting units ends it.
- With Build keys on, Esc cancels the last build of the open tab, newest first, as in modern RTS games; with nothing left to cancel it leaves build mode, and with a building on the cursor it puts the building back. After a tab key with no building selected, Esc cancels only within 5 seconds of your last build key; later it just leaves build mode, so an Esc meant for the menu costs you no build.
- Build keys mode (a tapped tab key) ends with its game: it no longer carries into a rejoin's loaded save or the next match.
- Shift+click an infantry or vehicle cameo queues 5 (structures build one at a time, as in the original game); attack-move works with unarmed units in the group (Phobos).
- Hold Shift to queue orders (move, attack, attack-move) and release it to carry them out; Shift+click on an enemy now queues an attack instead of selecting the enemy.
- Tab / Shift+Tab (Phobos's cycle selection) keep cycling safely when a unit they were stepping through is gone (an engineer that captured a building, a unit destroyed meanwhile): no crash, and never a wrong unit selected.
- The Keyboard page groups commands by what they do (Unit Commands, Selection, Building and Sidebar, Camera...), with the most used at the top. Click a heading to close or open its group; Teams, Taunts and Development start closed.
- Keyboard page: Backspace and Delete can be bound like any other key; right-click a command to clear its key.
- Keyboard page: a key always runs one command. Moving a key takes it off every command that had it, and the page says when your keys file has two commands on one key.
- Keyboard page: Save no longer closes the game when your keys file has a very long line from another mod.
- Keyboard page: a click on the empty part of the list does nothing, and double-clicking a group heading folds it once.
- Attack-move (V): a click made while the camera is scrolling always gives an attack-move, never a plain move.
- New hotkeys: next idle harvester (I, a Phobos command), next idle factory (Shift+I), attack-move (V), cycle selection (Tab / Shift+Tab, Phobos), select army (Ctrl+A), superweapon bar (Ctrl+W, Phobos's bar, on by default), captured units (Shift+C, a Phobos command), Sidebar Slot 1–10.

### Information
- Progress bars on the sidebar tabs (Phobos's, drawn and turned on by Battle Lab), bigger passenger and ore pips.
- Optional health bars on damaged units and colour-blind friendly player colours.
- Control group bar: hovering a slot while its factory is sold, destroyed or finishes what it was building no longer risks a crash.
- With the control group bar on, the sidebar and minimap take clicks again in multiplayer matches; the bar had cut them off.

### Settings
- Settings and crash reports are saved when the Battle Lab folder's name has letters Windows' own language doesn't use.
- Online play works when your Windows account name has letters your Windows language doesn't use (for example a Korean name on an English Windows).
- QoL Settings page (main menu Options and in game), with Classic / Hybrid / Modern presets.
- The in-game menu has the main menu's options; a new Keyboard page.
- Battle Lab's own menus and messages, and the window that opens after a crash, follow the game's language: German, French, Korean and Traditional Chinese.
- The control group bar's Construction Yard slot is in the game's language too (it read ALLIED / CONST. YARD in every language).
- The main menu's LAN button is in the game's language too.
- When you watch a match as observer in German or Korean, the unit and kill counts fit on the player cards (shorter wording; they ran past the card's edge).

### Online
- The game no longer downloads a map file from the host. If you don't have the host's map, it tells you so and you stay out of that match.
- One slow ping reading no longer makes a match start with orders that react late.
- Online play with friends without a server or account: Friends hub, Room Codes, Friend Codes, presence.
- Friend Codes have 13 characters, and the last 5 are private: someone who only has your Room Code can't send you friend requests.
- An Open room runs under its own short-lived ID, so a Room Code you post or show on stream no longer leads back to you. Friends still see you hosting, also when they come online after you opened the room; someone in your room learns your Friend Code only when you accept their friend request (or send them one).
- Player names with slurs or other listed words are refused, online and in LAN games: the game keeps the name you had.
- An Open room no longer now and then opens in a state where nobody can join it.
- A host whose game crashed in an Open room gets more time to come back online when rejoining, and can try again if the first try fails.
- A host who cancels a rejoin and opens Multiplayer can still rejoin after the next start: the room keeps its ID. Hosting a new game ends that offer, because the old Room Code no longer works.
- A Friends only room stays Friends only when its host rejoins after a crash.
- Friends can join again right after a host restarts the game, instead of being told the lobby is closed for about 40 seconds.
- Opening an Open room no longer crashes the game when ZeroTier is using its fallback connection.
- The game no longer crashes when that fallback connection drops while it is sending.
- Multiplayer no longer says "Can't get online" for a few seconds after you leave your own Open room.
- A Join link to a friend's Open room names the friend, instead of saying the host isn't on your friends list.
- A friend's row in their Open room no longer offers a + to send them a friend request.
- Esc closes a connection message such as "The host closed the game."; it used to keep it open.
- Join buttons on Discord: the Rally Point app posts a Join game button for a Room Code (`/host`, or right-click a message > Apps > Join button). Clicking it starts Battle Lab, or brings it forward, and asks before taking you into that room.
- Rally Point Join cards drop their Room Code and Join button after an hour and say the game ended, so nobody clicks into a room that closed long ago. Servers add Rally Point with the new link on the website to get this.
- A Rally Point Join button stops working an hour after it was posted, on every server, even when the card itself couldn't be updated; the page says the game has ended.
- Rally Point is harder to knock offline: one computer flooding it with requests is turned away.
- Rally Point forgets which channel and message a card is in, and who posted it, within two hours, even when it couldn't end the card.
- A Join button asks "Join it?" with the host's name when they are on your friends list, and otherwise says the room belongs to a player who is not on your friends list.
- Battle Lab takes a Room Code only from a link that starts with battlelab://join/, and Rally Point answers an odd request with an error instead of failing.
- A Join game button on Discord no longer now and then does nothing: the game sometimes dropped the link the moment it arrived.
- Joining with an old Room Code or Join button (the host closed the game, made a new code or hosted again) now says the lobby isn't open any more and to ask for a new code, instead of "Can't reach lobby.", which sounded like a network problem.
- Version check: players on different versions are told what differs instead of desyncing.
- Windows players who installed with Setup can join Linux players (and the reverse): the version check no longer counts a file Setup leaves out, which refused every such join with "your engine files are different".
- The Friends list shows the game type and map of the room a friend hosts or is in.
- A friend's "Hosting a game (2/3)" counts seats: the observer's extra row counts while it is open, and Closed rows don't count.
- Chat in a match shows two spaces between the player's name and the text, for easier reading.
- Chat filter: racist, homophobic and transphobic slurs, sexual words and "kys" show as **** in room and match chat, even spelled with dodges (n1gg3r, f.a.g). Common curses pass. Always on.
- Chat can no longer freeze a game: lines built to slow the chat filter are handled at once, a player can send at most 3 chat lines per 2 seconds (more are dropped), and invisible characters no longer slip a word past the filter.
- Start Game counts down 5 to 1 in the room's chat before the match starts, with a tick each second for every player (the same tick as the countdown after a rejoin); a player who presses Not Ready stops it.
- Rejoin after a crash: if your game crashes or closes mid-match, start it again and the main menu offers to rejoin (LAN and online). You get the match back with your explored map, the match stays paused until every player presses Ready, then counts down 5 seconds. Players can chat while it waits, and a player who is gone can be dropped after 2 minutes.

- Joining again after a full room: once the host opens a seat you get in. Before, a second try from the same game was ignored and ended in "didn't let you in".
- Picking a map in a game room warns "Choosing this map will eject ..." only when someone really has to leave: the observer's extra row is counted, and an observer who would be removed is warned about too.
- A 6-player map no longer shows a stray 8th row in the game room after Customize Battle.
- A player the host removed from an online room has to ask at the door again (Allow / Deny) before getting back in, even without leaving the host's game list first, and even when many strangers knock at the same time.
- A busy online room no longer leaves a newcomer waiting at the door forever after many players were let in or turned away: someone let in who has since left makes room, so the host is asked; if nobody can, the newcomer is told the host did not let them in.
- A player whose game stalls in a game room long enough for the host to drop them (a pop-up, a frozen window) now gets "Lost contact with the host." and goes back to the lobby, instead of sitting on in a room that no longer lists them.
- When the host drops a stalled player, the room chat no longer shows a stray "joined the game." / "left the game." pair as that player's game catches up.
- On LAN, a player who stops hearing the host of their game room (a lost connection, the host's PC gone) now gets "Lost contact with the host." after about 8 seconds and goes back to the lobby, instead of sitting in a dead room.
- Online too: when the host's game freezes in the game room (or right after a match, in the rematch room), the other players get "Lost contact with the host." after about 8 seconds and go back to the lobby, instead of waiting in a dead room.
- After being removed from an online room, you no longer get a second "The host closed the game." box when that host later leaves.
- Removing a player from a game room does what the host picked (Open, Closed or an AI level) even if someone joins, leaves or the map changes while the "Remove ...?" box is up.
- The Start countdown stops ("the game settings changed") when the host changes the map, Customize Battle, an AI row or their own row while it counts.
- The Start countdown also stops ("Countdown stopped by the host.") when a pop-up opens for the host while it counts (Remove a player?, Leave?, a player at the door, New code?), instead of starting the match the moment the host answers it.
- Player names with letters like ä, é or ø work in game rooms: "Lost contact with ..." names them in full, and their ping marks and + button sit on the right row.
- Player names are at most 15 letters (was 16): a 16-letter name got no ping mark and no + button in the room.
- An online room hosted for a long time with many players coming and going keeps showing ping marks and the + button for new joiners.
- A busy online lobby no longer turns a newcomer away with "Can't reach lobby." once 16 players have passed through: someone who has already gone makes room.
- While a rejoining player is being sent the match, the Drop button waits ("Drop waits while the match is being sent."). Before, a Drop pressed then was undone by the load and brought the player back with no connection.
- A missing player can no longer keep the Drop button greyed for good by sending a match that never arrives, or by never finishing the one sent to them.
- With three or more players: a Drop pressed while another player's game is loading a rejoin now counts there too. Before, that game could keep waiting for the dropped player.
- Two teammates dropped at the same moment now both hand their bases to the teammate still playing. Before, they could pass their bases to each other and both blow up.
- A match no longer hangs on the loading screen for two minutes, and then starts without a player, when two of that player's loading reports arrive in the wrong order (an original game bug).
- With three or more players: a game that missed a rejoin request no longer agrees to the rejoin and then stays behind in the old match. The others wait a moment for it to hear the request.
- When a rejoin is given up, the Drop button opens again on every PC, even if a network packet is lost on the way.
- A Drop pressed just as another player's game starts sending the match to a rejoining player now counts. Before, the load could undo it and bring the dropped player back with no connection.
- A game that froze mid-match and was closed and started again now gets the match: before, the frozen game could take it first and the restarted one waited for nothing.
- A rejoin no longer leaves a player stuck on "Receiving the match..." for minutes when the host's "load now" got lost on the way: the host keeps telling them for 2 more minutes, and they join as soon as it gets through.
- In games of 3 or more, a rejoining player who already has the match no longer loses it when a second player starts sending it too; the second copy waits its turn.
- If the match fails to load on your PC during a rejoin (a damaged file or a full disk), the game says so and closes, and you get back in with Rejoin from the main menu; before, it went on out of step with everyone else.
- In games of 3 or more, if the game sending the match to a rejoining player crashes on the way, the next player's game takes over about 30 seconds later instead of after 3 minutes.
- In games of 3 or more, a player who was dropped earlier no longer stops a rejoin: the restarted game used to wait for them forever and never reached the Ready step.
- A rejoin whose connection to the other players fails after the match was received no longer leaves you stuck in a match nobody else sees: the game says so and closes, and Rejoin in the main menu tries again.
- Quitting a match with Alt+F4 no longer makes the next start ask "Your last match is still going. Rejoin it?": you left on purpose, so there is nothing to rejoin.
- Copy details on an online error box no longer risks freezing the game when a player joins or leaves at that same moment.
- A room's player rows, ping marks and + buttons follow only the host's list: another player's modified game can't rearrange them.
- A player who left your room can no longer linger as a ghost row that blocks Start Game: the room drops them after a few seconds.
- Only the host of the room you played in can take you back to its next room after a match: another PC on the network can no longer make your lobby join its room.
- When your game rejoins a match after a crash, it checks the match settings it is sent and refuses ones that are out of range instead of using them.
- If a player drops while the Keyboard page is waiting for a new key, the waiting box gets your keys: chat and Esc work, and nothing you type there becomes a key binding.
- When a dropped player comes back while you have a menu open, "<name> reconnected." and the waiting box's chat lines show at once, not only after you close the menus.
- If online play fails to start, the Multiplayer screen says "Can't get online" at once (and your Friend Code reads "offline") instead of "starting..." for the rest of the session, and joining a room says it couldn't start instead of waiting on a connection that never comes.
- If your internet works but your network blocks online play, the Multiplayer screen says so and suggests another network, instead of telling you to check your internet connection.
- Online matches start in step on every PC: a player who set a different network send rate no longer makes the others miss the host leaving (they used to fall into the reconnect box).
- Online: when the host quits a match of three or more players, the others play on together instead of losing contact with each other.
- A dropped player who tries to rejoin is told at once that they were dropped, instead of waiting up to 20 seconds.
- If the game crashes, wiping your online keys can no longer hang it before the crash report is written.
- A full crash dump no longer contains your private online key.
- A Drop vote with a made-up player number, as a modified game could send, is ignored.
- With three or more players, a single Drop vote from a modified game can no longer remove a player who is still connected. If some players can still hear the missing player, all the others have to press Drop.
- A modified game can no longer have a connected player's base taken away by sending the drop order itself, without any vote.
- A modified game can no longer surrender, leave or give other orders in another player's name: they count for the player who sent them.
- A modified game can no longer crash the other players' games with a broken group order.
- A modified game can no longer crash the other players' games with an order that claims more data than it carries.
- A modified game can no longer crash the other players' games with an order that is cut off in the middle.
- A modified game can no longer crash the other players' games with an alliance, superweapon or animation order that names something that doesn't exist.
- A modified game can no longer give orders to another player's units or buildings.
- The waiting box says "You dropped X" only when the player really is dropped. While the drop waits for the others, it says they have to press Drop too.
- A player who was dropped from a match, using a modified game, can no longer stay listed as one of its players by sending save-transfer packets.
- A modified game can no longer make another player leave the match, or crash the other players' games with a broken production, timing, mission or other order. Orders a normal game never sends are ignored.
- A modified game can no longer build away from its own base, and can no longer save the match over and over to stall the other players' games and fill their disks.
- When a player rejoins, a modified game can no longer get its own save loaded just by sending it first, or hold up the rejoin with a save nobody asked for.
- Guessing a Room Code is limited whether or not Host approval is on. While someone is guessing on a large scale, the host is asked before a stranger gets in.
- A host whose first try to rejoin an online match fails can try again: the other players' games still answer.

### Install
- A launcher: Battle Lab opens on its own window with Play, Check for updates (with a download bar), Settings (repair, uninstall), and links to the website and GitHub. Setup is the same window before Battle Lab is installed.
- Updates are checked for Battle Lab's signature before they install: an update that isn't signed by Battle Lab is refused and never run.
- Setup finds Yuri's Revenge (Steam, EA app / Origin, CD), copies it to its own folder and leaves the original untouched; repair and uninstall from Windows Settings › Apps.
- A tidy Battle Lab folder: it holds only Battle Lab.exe, Repair or Uninstall.exe, Licenses and a Game folder with the game copy and everything else. An earlier install moves over on its next update or repair, saves, settings and hotkeys included.
- Uninstall removes a linked folder inside Battle Lab (a junction to maps or saved games kept elsewhere) without deleting what it points to.
- Uninstall keeps the saved games in Battle Lab's own folder (SAVE0001.SAV ..., the campaign's mission saves), not only those in Saved Games, as its last page says.
- Setup allows the game through Windows Firewall, so Windows doesn't interrupt your first online game: one admin confirmation, and No is fine. Repair also lifts a block from an earlier Cancel; uninstall removes the rule.
- Setup says which language Battle Lab will be in (the language of the game it copies) and how to change it later.
- The launcher and Setup are in German, French, Korean and Traditional Chinese as well as English.
- Setup takes a folder typed or pasted with a backslash at the end, in quotes or with spaces around it; an install that stops offers Back to pick another folder.
- Installing into a folder that already has other things in it puts Battle Lab in a "Battle Lab" folder of its own there, and uninstall never empties a folder that isn't Battle Lab's.
- Installing again into the folder an uninstall left behind goes back into that folder and finds your saved games and settings (it used to make Battle Lab\Battle Lab); uninstall's last page names only what it really kept.
- On Linux (Wine), uninstall also removes Battle Lab's entry from the Linux app menu and desktop.
- Closing the launcher while it checks a downloaded update no longer leaves the setup file in Windows' Temp folder.
- Setup's search for Yuri's Revenge also finds an install that Windows records only in its 64-bit registry.
- Setup refuses a game folder inside the Battle Lab folder (Battle Lab's own Game folder, say, after a Windows reinstall), also through a linked folder: it used to empty every game file and save there.
- Repair, Uninstall and Update in a copied or moved Battle Lab folder no longer act on the installed copy elsewhere: Setup says which copy is installed and changes nothing, and keeps the Windows Settings › Apps entry.
- An update or repair that stops half way keeps the old launcher, which still offers the update, instead of a new launcher saying "up to date" over old game files; the error says to run Repair.
- On Linux (Wine), Setup looks for Yuri's Revenge in the Linux Steam's folders and libraries, takes a folder pasted as /home/..., and its hints are written for Linux.
- Save Report in the crash dialog (the dialog is Phobos's): it packs one crash's files into a zip.
- The launcher and Setup use the website's type: Russo One for headings and buttons, Barlow for the text.
- The launcher stays open when you press Play: it waits in the taskbar while you play and comes back when you leave the game. Settings › "Close the launcher when the game starts" closes it instead.
- The launcher and Setup have a Discord button that opens the invite to the Battle Lab community Discord.
- The launcher and Setup windows appear in one piece, already fully drawn, instead of the buttons showing first.
- Battle Lab has its own logo: a battered red cog with BL glowing in its core and a spanner across it. It is on the launcher and Setup: their windows, taskbar buttons, shortcuts, Task Manager and Windows Settings › Apps.
- The game keeps its own Yuri's Revenge icon and name on the taskbar, in Alt+Tab, Task Manager, Explorer and the firewall prompt; the Battle Lab logo is only on the launcher and Setup.
- With another copy of Yuri's Revenge already open (the original game, another mod), Play no longer takes it for Battle Lab's game: the launcher says when its game didn't start instead of hiding in the taskbar or closing. A Room Code link brings Battle Lab's game to the front, not the other copy.
