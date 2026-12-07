#!/bin/sh
# Builds and runs tools/test_save_journal.c (runtime/save_journal.c: the save folder's recovery journal) on this machine
# (Linux / WSL Ubuntu with gcc), with ASan + UBSan. OUT=<dir>: the scratch save folder (default /tmp/test_save_journal)
# From Windows:  wsl -e bash -lc 'sh /mnt/d/Projetos/Jogos/Android/BOTWRecomp/tools/test_save_journal.sh'
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${OUT:-/tmp/test_save_journal}
BIN=${BIN:-/tmp/test_save_journal_bin}
gcc -std=gnu11 -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined -o "$BIN" \
    "$HERE/test_save_journal.c" "$HERE/../runtime/save_journal.c"
rm -rf "$OUT"
mkdir -p "$OUT"
"$BIN" "$OUT"
rm -rf "$OUT"
