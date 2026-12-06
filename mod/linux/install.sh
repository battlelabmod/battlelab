#!/bin/sh
# Battle Lab test install for the Linux PC (Mint 22 / Ubuntu 24.04).
#   sh install.sh wine   -> installs Wine from the distro (needs sudo: the user types the password)
#   sh install.sh game   -> unpacks the game + Windows Python into ~/Games/BattleLab, makes the Wine prefix
set -e
SRC="$(cd "$(dirname "$0")" && pwd)"
DEST="$HOME/Games/BattleLab"
export WINEPREFIX="$HOME/.wine-battlelab"
export WINEARCH=win32

case "$1" in
wine)
  sudo dpkg --add-architecture i386
  sudo apt-get update
  sudo apt-get install -y --install-recommends wine wine32:i386 unzip
  wine --version
  ;;
game)
  for f in battlelab-game.zip battlelab-extra.zip movmd03.mix python-3.12.8-embed-win32.zip; do
    [ -f "$SRC/$f" ] || { echo "missing $SRC/$f"; exit 1; }
  done
  (cd "$SRC" && sha256sum -c SHA256SUMS) || { echo "checksum mismatch"; exit 1; }
  mkdir -p "$DEST"
  unzip -oq "$SRC/battlelab-game.zip" -d "$DEST"
  cp "$SRC/movmd03.mix" "$DEST/"   # the game stops at start-up without it (other movie archives aren't needed)
  unzip -oq "$SRC/battlelab-extra.zip" -d "$DEST"
  mkdir -p "$DEST/python"
  unzip -oq "$SRC/python-3.12.8-embed-win32.zip" -d "$DEST/python"
  chmod +x "$DEST/play.sh"
  WINEDLLOVERRIDES="mscoree,mshtml=" wineboot -i
  echo "done: $DEST  (prefix $WINEPREFIX)"
  ;;
*) echo "usage: sh install.sh wine|game"; exit 2 ;;
esac
