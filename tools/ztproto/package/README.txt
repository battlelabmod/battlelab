YR QoL - network test (about 2 minutes)
=======================================

This checks whether two PCs in different homes can reach each other through
ZeroTier's free network, and how fast. That decides whether the Red Alert 2 mod
can offer "play with friends" without anyone running a server. Nothing gets
installed and no game is needed. It's a small test program, ztping.exe.

STEPS
1. Both people unzip this folder anywhere (e.g. the Desktop).
2. HOST: double-click "1-HOST.cmd". After about 10 seconds it shows
   "Send your friend this test ID: xxxxxxxxxx". Send that ID to your friend
   (text, Discord...). Leave the window open.
3. FRIEND: double-click "2-JOIN.cmd", type the ID, press Enter.
   It runs for about 1 minute, then opens the folder with result.txt.
4. FRIEND: send result.txt to the host. Then both can close the windows.

NOTES
- Windows may say "Windows protected your PC" (the program isn't signed):
  click "More info", then "Run anyway". If Windows Firewall asks, click "Allow".
- Privacy: the two PCs connect directly where they can, so (like any online
  game) each side's network layer sees the other's internet address. The
  program sends only short "ping" messages and nothing from your PC.
- Each PC gets a random test identity, stored in the id-host / id-join folders
  next to the program. Delete the whole folder afterwards to remove everything.
- Built from ZeroTier's libzt. Licences are in the "licenses" folder.
