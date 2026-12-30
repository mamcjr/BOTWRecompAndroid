#!/bin/sh
# Builds and runs tools/test_settings_io.c (runtime/settings.c's export / import, built as for Android) on this machine,
# with ASan + UBSan. Needs SDL3's headers (android/deps/out, or SDL3_INCLUDE=<dir>); the few SDL calls are the test's own.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
R="$HERE/.."
OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT
mkdir -p "$OUT/sys"
printf '#define PROP_VALUE_MAX 92\nstatic inline int __system_property_get(const char *n, char *v) { (void)n; *v = 0; return 0; }\n' \
    > "$OUT/sys/system_properties.h"
${CC:-cc} -std=gnu11 -O1 -g -Wall -fsanitize=address,undefined -fno-sanitize-recover=undefined -D__ANDROID__ \
    -I"$OUT" -I"${SDL3_INCLUDE:-$R/android/deps/out/include}" -I"$R/runtime" -o "$OUT/test_settings_io" \
    "$HERE/test_settings_io.c" "$R/runtime/settings.c" "$R/runtime/hle/bindings.c" -lpthread -lm
TMPDIR="$OUT" "$OUT/test_settings_io" 2> "$OUT/log" || { tail -30 "$OUT/log"; exit 1; }
