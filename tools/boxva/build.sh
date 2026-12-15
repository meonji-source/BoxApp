#!/bin/sh
# Builds box_drv_video.so (the guest VA-API driver) inside Alpine (musl).
# Usage: build.sh <repo root> <output file>
set -eu
gcc -O2 -Wall -Wextra -Wno-deprecated-declarations -shared -fPIC \
    -I"$1/tools/boxva/include" \
    "$1/tools/boxva/boxva.c" -o "$2"
