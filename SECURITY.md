# Security policy

## Reporting a problem

If you find a security problem in Battle Lab, for example a way to join a room without permission, to find a player's Friend Code or internet address, to crash or take over another player's game online, or to make Setup or the launcher run something it shouldn't, please report it **privately**:

1. Open the repository's **Security** tab.
2. Click **Report a vulnerability** and describe what you found and how to reproduce it.

Only the maintainer sees the report. Please don't post it as a public issue, in Discord or anywhere else until a fix is out, and never post anyone's Friend Code.

Battle Lab has one maintainer, so replies are best effort: expect an answer within about a week. There is no bug bounty. With your permission, you'll be credited in the CHANGELOG once a fix ships.

## Supported versions

Only the latest release gets fixes. If you're on an older version, update first and check the problem is still there.

## What's covered

- Battle Lab's own code: online play (rooms, Room Codes, Friend Codes, the friends list), the launcher, Setup and the engine changes in this repository.
- Problems in the original game, or in the projects Battle Lab builds on (Phobos, Ares, cnc-ddraw, ZeroTier and the others listed in the README), belong with those projects. If one of them affects Battle Lab, tell us anyway and we'll pass it on or work around it.
