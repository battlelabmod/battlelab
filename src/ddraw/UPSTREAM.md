# Where this code comes from

Battle Lab's display layer (`ddraw.dll`). It started as **cnc-ddraw** by FunkyFr3sh
(https://github.com/FunkyFr3sh/cnc-ddraw), release **v7.1.0.0**, commit
`541b5de218ec3fbd6ea91e606ebfadc07c1786b0`, MIT licence (see `LICENSE`, kept as it was).
The Win32 dialog input forwarding (`fixchilds=5`) follows robnadin/cnc-ddraw-ra2 (MIT).

Since 2026-12-11 this folder is our own source, edited here directly.
Until then our changes were kept as a patch on top of that commit (`mod/engine/cnc-ddraw-qol.patch`);
this folder holds that commit with the patch applied, plus the project-file and export lines the patch
did not carry (`cnc-ddraw.vcxproj`, `cnc-ddraw.vcxproj.filters`, `exports.def`).

Build: `scripts/build-cnc-ddraw.ps1` (Release|Win32, Visual Studio 2022 Build Tools).
Picking up a fix from upstream: see docs/engine/display.md, "Display layer source".
