#!/bin/sh
# Builds the guest-side libraries for a glibc guest (Ubuntu/Debian), the counterpart of the Alpine build.sh next to each source.
# Usage: build.sh <repo root> <output dir>. Outputs lib<name>_g.so (the _g suffix keeps them next to the musl ones in the APK's jniLibs).
set -eu
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq >/dev/null
apt-get install -y -qq --no-install-recommends build-essential libwayland-dev libwayland-bin libasound2-dev libvulkan-dev >/dev/null
R=$1; O=$2; mkdir -p "$O"
T=$(mktemp -d)
wayland-scanner client-header "$R/wayland/protocol/box-buffers-v1.xml" "$T/box-buffers-v1-client-protocol.h"
wayland-scanner private-code "$R/wayland/protocol/box-buffers-v1.xml" "$T/box-buffers-v1-protocol.c"
gcc -O2 -Wall -Wextra -shared -fPIC -I"$T" "$R/tools/boxgbm/boxgbm.c" "$T/box-buffers-v1-protocol.c" -o "$O/libboxgbm_g.so" -lwayland-client -ldl -lpthread
gcc -O2 -Wall -Wextra -shared -fPIC "$R/tools/boxfs/boxfs.c" -o "$O/libboxfs_g.so" -ldl -lpthread
gcc -O2 -Wall -Wextra -shared -fPIC -DPIC "$R/tools/boxalsa/boxalsa.c" -o "$O/libboxalsa_g.so" -lasound -lpthread
gcc -O2 -Wall -Wextra -Werror -shared -fPIC -fvisibility=hidden "$R/tools/boxvk/boxvk.c" -o "$O/libboxvk_g.so" -lpthread
ls -l "$O"
