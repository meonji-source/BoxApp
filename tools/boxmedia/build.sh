#!/bin/sh
# Builds libboxmedia.so (MediaCodec side of the guest VA-API bridge) with the NDK.
# Run from Termux, not inside Alpine: the app side is bionic.
# Usage: build.sh <repo root> <output file>
set -eu
NDK=${NDK:-$HOME/android-sdk/ndk/29.0.14206865}
CC=$NDK/toolchains/llvm/prebuilt/linux-aarch64/bin/aarch64-linux-android26-clang
$CC -O2 -Wall -Wextra -shared -fPIC \
    -o "$2" \
    "$1/tools/boxmedia/boxmedia.c" \
    -landroid -lmediandk -llog
