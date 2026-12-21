#!/bin/sh
set -eu
JNI_HEADER="$(find /usr/lib/jvm -name jni.h -print -quit 2>/dev/null || true)"
if [ -z "$JNI_HEADER" ]; then
    echo "JDK JNI headers are required for the Android UI syntax check" >&2
    exit 1
fi
JNI_DIR="$(dirname "$JNI_HEADER")"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
mkdir -p "$TMP/SDL3"
cat > "$TMP/SDL3/SDL.h" <<'EOF'
#pragma once
#ifdef __cplusplus
extern "C" void *SDL_GetAndroidJNIEnv(void);
#endif
EOF
cat > "$TMP/SDL3/SDL_system.h" <<'EOF'
#pragma once
#ifdef __cplusplus
extern "C" void *SDL_GetAndroidJNIEnv(void);
#endif
EOF
clang++ -std=c++17 -fsyntax-only -x c++ -D__ANDROID__ \
    -I"$TMP" -Ithird_party/imgui -I"$JNI_DIR" -I"$JNI_DIR/linux" \
    runtime/ui/i18n.mm
echo "Android i18n C++ syntax check PASS"
