#!/bin/sh
# Build the Flyme event adapter (aarch64) for SwipeReaper.
#
# Usage:
#   NDK_BIN=/path/to/ndk/toolchains/llvm/prebuilt/linux-x86_64/bin \
#     ./adapt/build-srlogcat.sh
#
# The daemon is statically linked and calls /system/bin/logcat directly, so the
# adapter is built dynamically against the device's bionic (API 27 = Android 8.1).
set -eu

NDK_BIN="${NDK_BIN:-}"
if [ -z "$NDK_BIN" ]; then
    for candidate in \
        "$HOME/Android/Sdk/ndk/30.0.16248370/toolchains/llvm/prebuilt/linux-x86_64/bin" \
        "$HOME/Android/Sdk/ndk/30.0.16248370/toolchains/llvm/prebuilt/windows-x86_64/bin" \
        "$HOME/Android/Sdk/ndk/27.0.12077973/toolchains/llvm/prebuilt/linux-x86_64/bin"; do
        if [ -d "$candidate" ]; then NDK_BIN="$candidate"; break; fi
    done
fi

if [ -z "$NDK_BIN" ] || [ ! -d "$NDK_BIN" ]; then
    echo "error: set NDK_BIN to the NDK clang bin directory" >&2
    exit 1
fi

CC="$NDK_BIN/aarch64-linux-android27-clang"
if [ ! -x "$CC" ]; then
    echo "error: $CC not found" >&2
    exit 1
fi

echo "building with $CC"
"$CC" -Os -s -Wall -Wextra -o adapt/srlogcat adapt/srlogcat.c
cp adapt/srlogcat bin/srlogcat
echo "built adapt/srlogcat -> bin/srlogcat"
file adapt/srlogcat 2>/dev/null || true