# Contributing to Battle Lab

Thanks for your interest. Battle Lab is a small project with one maintainer. The most useful help is bug reports and ideas; code comes from approved collaborators.

## Bug reports and ideas: always welcome

Open an [issue](../../issues/new/choose) using the bug report or idea form. For a crash, attach the zip from **Save Report** in the crash dialog. Never post your Friend Code. A security problem goes in a private report instead: see [SECURITY.md](SECURITY.md).

## What fits the mod

- **No balance changes.** Units, costs, damage and AI stay as they are. Battle Lab only changes how the game is controlled and displayed.
- **Classic look.** No extra numbers or overlays on screen. Information shows the way the original game would have shown it.
- **New features come with a QoL Settings toggle** where it makes sense, so players can keep the original behaviour.
- **Online play stays in sync:** anything that touches gameplay has to give the same result on every PC.

## Code changes: approved collaborators only

Pull requests are open only to collaborators the maintainer has added; outside pull requests are turned off. Battle Lab is tested in the real game, including online matches between two PCs, and a change that looks small can desync online play, so every change goes through that process.

If you have a fix or a feature in mind, describe it in an issue (code snippets welcome); good ideas get built and credited. If you'd like to help regularly, say so in an issue, and you may be added as a collaborator.

Collaborators:

- Follow [docs/DEVELOPING.md](docs/DEVELOPING.md) to build and run the mod from a dev copy.
- Engine changes go in through `src/phobos` and `scripts/build-phobos.ps1 -ExportPatch` (`mod/engine/phobos-qol.patch`), display changes straight in `src/ddraw` (tracked source) and `scripts/build-cnc-ddraw.ps1`.
- Say how you tested what you changed (the automated tests are part of the development copy only).
- Never commit game files: the repo holds no Westwood or EA assets.
- By contributing, you agree your contribution is licensed under the [GNU GPL version 3](LICENSE), like the rest of Battle Lab.

Much of Battle Lab is developed with AI assistance (see the README). AI-assisted work from collaborators is fine as long as you have tested it and can explain it.
