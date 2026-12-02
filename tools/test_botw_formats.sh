#!/bin/sh
# Builds tools/test_botw_formats.c (+ runtime/botw_formats.c) for Android arm64 with the NDK clang, pushes it and the
# few game files it reads to a phone over adb, runs it there and deletes what it pushed.
#   SERIAL=<adb serial>  the phone (default: the Galaxy S23; this repo's shared POCO is NOT used here)
#   ROMFS=<dir>          the extracted 1.0.0 RomFS on this PC (game files: read from there, never copied into the repo)
#   NDK=<dir>            the NDK (default: 30.0.16248370 in the SDK)
#   BUILD_ONLY=1         compile only (no phone)
set -eu
export MSYS_NO_PATHCONV=1   # (Git Bash: give adb D:/... paths as they are)

HERE=$(cd "$(dirname "$0")" && { pwd -W 2>/dev/null || pwd; })   # (a D:/... path under Git Bash: clang.exe needs it)
SERIAL=${SERIAL:-RQCX505E8WV}
ROMFS=${ROMFS:-D:/Projetos/Jogos/Android/BOTWRecomp/Dump/01007EF00011E000/romfs}
NDK=${NDK:-C:/Users/junio/AppData/Local/Android/Sdk/ndk/30.0.16248370}
CLANG="$NDK/toolchains/llvm/prebuilt/windows-x86_64/bin/clang.exe"
OUT=${OUT:-build/botwfmt_build}
REMOTE=/data/local/tmp/botwfmt

mkdir -p "$OUT"
"$CLANG" --target=aarch64-linux-android30 -std=c11 -O1 -g -Wall -Wextra -o "$OUT/test_botw_formats" \
    "$HERE/test_botw_formats.c" "$HERE/../runtime/botw_formats.c"
echo "built $OUT/test_botw_formats"
[ "${BUILD_ONLY:-0}" = 1 ] && exit 0

ADB="adb -s $SERIAL"
$ADB get-state >/dev/null   # (fails when the phone is not connected)
cleanup() { $ADB shell "rm -rf $REMOTE" >/dev/null 2>&1 || true; }
trap cleanup EXIT
$ADB shell "rm -rf $REMOTE; mkdir -p $REMOTE/romfs/Actor/Pack $REMOTE/romfs/Pack $REMOTE/romfs/System/Resource $REMOTE/out"
$ADB push "$OUT/test_botw_formats" $REMOTE/ >/dev/null
$ADB push "$ROMFS/Actor/ActorInfo.product.sbyml" $REMOTE/romfs/Actor/ >/dev/null
$ADB push "$ROMFS/Actor/Pack/Dm_PlayerStole2.sbactorpack" $REMOTE/romfs/Actor/Pack/ >/dev/null
$ADB push "$ROMFS/Pack/TitleBG.pack" $REMOTE/romfs/Pack/ >/dev/null
$ADB push "$ROMFS/System/Resource/ResourceSizeTable.product.srsizetable" $REMOTE/romfs/System/Resource/ >/dev/null
$ADB shell "cd $REMOTE && chmod 755 test_botw_formats && ./test_botw_formats romfs out; echo exit=\$?"
