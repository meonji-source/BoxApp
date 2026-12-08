#!/bin/sh
# Builds libboxgbm.so inside Alpine (musl), like the guest. Usage: build.sh <repo root> <output file>
set -eu
apk add --no-cache build-base wayland-dev >/dev/null
T=$(mktemp -d)
wayland-scanner client-header "$1/wayland/protocol/box-buffers-v1.xml" "$T/box-buffers-v1-client-protocol.h"
wayland-scanner private-code "$1/wayland/protocol/box-buffers-v1.xml" "$T/box-buffers-v1-protocol.c"
gcc -O2 -Wall -Wextra -shared -fPIC -I"$T" "$1/tools/boxgbm/boxgbm.c" "$T/box-buffers-v1-protocol.c" -o "$2" -lwayland-client -ldl -lpthread
