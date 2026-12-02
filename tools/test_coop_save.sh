#!/bin/sh
# Builds and runs tools/test_coop_save.c on this machine (Linux / WSL Ubuntu with gcc), with ASan + UBSan.
#   ROMFS=<dir>   an extracted RomFS with the 1.8.2 / 1.9.0 save format (game files: only read)
#   SAVES="<save_0 dirs>"  saves to test with (only read; at least two 1.8.2 / 1.9.0 slots and an option.sav)
#   OUT=<dir>     scratch (the table cache and test saves: keep it OUTSIDE the repo)
#   FUZZ=<rounds> LIST=<class number>
# From Windows:  wsl -e bash -lc 'sh /mnt/d/Projetos/Jogos/Android/BOTWRecomp/tools/test_coop_save.sh'
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
ROMFS=${ROMFS:-$REPO/Dump/01007EF00011E000_v182/romfs}
SAVES=${SAVES:-$REPO/backup-saves-2026-11-01/v190-save_0 $REPO/build/issue333-reporter-save $REPO/backup-saves-2026-10-31/v160-save/save_0}
OUT=${OUT:-/tmp/coop_save_test}
BIN=${BIN:-/tmp/test_coop_save_bin}
gcc -std=c11 -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined -o "$BIN" \
    "$HERE/test_coop_save.c" "$REPO/runtime/coop_save.c" "$REPO/runtime/botw_formats.c" -lm
mkdir -p "$OUT"
# shellcheck disable=SC2086  (a list of folders)
"$BIN" "$ROMFS" "$OUT" $SAVES
