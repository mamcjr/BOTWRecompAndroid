#!/bin/sh
# Builds and runs tools/test_coop_overlay.c on this machine (Linux / WSL Ubuntu with gcc), with ASan + UBSan.
#   ROMFS=<dir>  the extracted 1.0.0 RomFS (game files: read from there, never copied into the repo)
#   OUT=<dir>    where the overlay is built: made of game data, keep it OUTSIDE the repo (default /tmp/coop_overlay_test)
# From Windows:  wsl -e bash -lc 'sh /mnt/d/Projetos/Jogos/Android/BOTWRecomp/tools/test_coop_overlay.sh'
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
ROMFS=${ROMFS:-/mnt/d/Projetos/Jogos/Android/BOTWRecomp/Dump/01007EF00011E000/romfs}
OUT=${OUT:-/tmp/coop_overlay_test}
BIN=${BIN:-/tmp/test_coop_overlay_bin}
gcc -std=c11 -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined -D_POSIX_C_SOURCE=200809L -o "$BIN" \
    "$HERE/test_coop_overlay.c" "$HERE/../runtime/coop_overlay.c" "$HERE/../runtime/botw_formats.c"
rm -rf "$OUT"
"$BIN" "$ROMFS" "$OUT"
