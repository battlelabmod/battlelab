#!/bin/sh
# Battle Lab: Yuri's Revenge under Wine (Linux test machine).
# Our ddraw.dll (cnc-ddraw) and wsock32.dll (LAN + ZeroTier) must win over Wine's builtins.
cd "$(dirname "$0")" || exit 1
export WINEPREFIX="${WINEPREFIX:-$HOME/.wine-battlelab}"
export WINEARCH=win32
export WINEDLLOVERRIDES="ddraw=n,b;wsock32=n,b;mscoree,mshtml="
export YRQOL_EVALOG=1
# The engine DLLs in a fixed order, the same as Play.cmd on Windows (the order decides a save's layout).
# The game starts by itself and our ddraw.dll places the DLLs' hooks, as on Windows (no Syringe.exe since 0.3.0).
export BATTLELAB_HOOK_DLLS=CnCNet-Spawner.dll,Phobos.dll
exec wine gamemd.exe -HideVersionWarning=0.5.0.0-alpha2 "$@"
