#!/bin/bash
# Starts FM4ever from its own folder (the Linux build without setup). Everything it writes (the log, the saves) goes in
# this folder: portable.txt keeps it there. Run it from a terminal (Konsole) to see the start; the full log is
# the newest file in logs/.
cd "$(dirname "$(readlink -f "$0")")" || exit 1
if [ ! -f game/default.xex ]; then
  echo "FM4ever: no game/default.xex here. Copy your Disc 1 files into the game folder first (README.txt)."
  exit 1
fi
exec ./FM4ever "$@"
