#!/bin/sh
# Builds and runs tools/test_bnp.c on this machine (Linux / WSL Ubuntu with gcc), with ASan + UBSan.
#   ROMFS=<dir>  the extracted RomFS (game files: read from there, never copied into the repo)
#   BNP=<file>   a Switch .bnp (BCML mod) - the tests expect an outfit mod sold at Kara Kara (Hanabi Outfit 1.0.0).
#                Not set: only the tests with made-up files, that need no game files
#   WORK=<dir>   where it is unpacked and merged: made of game data, keep it OUTSIDE the repo
# From Windows:  wsl -e bash -lc 'BNP=/mnt/c/.../hanabioutfit_100.bnp sh /mnt/d/Projetos/Jogos/Android/BOTWRecomp/tools/test_bnp.sh'
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
R="$HERE/.."
ROMFS=${ROMFS:-/mnt/d/Projetos/Jogos/Android/BOTWRecomp/Dump/01007EF00011E000/romfs}
BNP=${BNP:-}
WORK=${WORK:-/tmp/bnp_test}
BIN=${BIN:-/tmp/test_bnp_bin}
L="$R/third_party/lzma"
# (alignment: the LZMA SDK reads unaligned words on purpose, on CPUs that allow it)
gcc -std=c11 -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-sanitize=alignment -D_POSIX_C_SOURCE=200809L \
    -D_DEFAULT_SOURCE -D_DARWIN_C_SOURCE -I"$L" -o "$BIN" \
    "$HERE/test_bnp.c" "$R/runtime/bnp.c" "$R/runtime/bnp_7z.c" "$R/runtime/bnp_parse.c" "$R/runtime/msbt.c" \
    "$R/runtime/botw_formats.c" \
    "$L/7zAlloc.c" "$L/7zArcIn.c" "$L/7zBuf.c" "$L/7zCrc.c" "$L/7zCrcOpt.c" "$L/7zDec.c" "$L/7zFile.c" "$L/7zStream.c" \
    "$L/Bcj2.c" "$L/Bra.c" "$L/Bra86.c" "$L/BraIA64.c" "$L/CpuArch.c" "$L/Delta.c" "$L/Lzma2Dec.c" "$L/LzmaDec.c" -lm
if [ -n "$BNP" ]; then "$BIN" "$ROMFS" "$BNP" "$WORK"; else "$BIN" "$WORK"; fi
