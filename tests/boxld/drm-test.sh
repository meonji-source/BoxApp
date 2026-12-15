#!/bin/sh
# The stand-in GPU in boxld (BOX_DRM): libdrm's lookups and the DRM ioctls answered on syscalls, with no LD_PRELOAD. Compiled
# against Alpine's libdrm, run as the guest's own program under boxld.
# The decision table: the device number seen through an open fd is decided by the guest program's basename. A plain guest
# (drm-test) sees 0:0 so Zink takes the first Vulkan GPU; kwin_wayland sees the real 226:128 so its dmabuf feedback tells
# Chromium the actual device. Path lookups stay 226:128 for both. A run without BOX_DRM must fail (the node is absent).
set -u
docker rm -f drm >/dev/null 2>&1
docker run --name drm -v "$PWD/tests/boxld:/t:ro" arm64v8/alpine:3.22 sh -c 'apk add -q --no-cache gcc musl-dev libdrm-dev >/dev/null && gcc -O1 -I/usr/include/libdrm -o /drm-test /t/drm-test.c -ldrm' || { echo "build failed"; exit 1; }
R=$(mktemp -d); docker export drm | tar -x -C "$R"
chmod 755 out/libboxld.so
mkdir -p "$R/tmp" "$R/root"; chmod 1777 "$R/tmp"
sh tools/boxroot/drmtree.sh "$R/tmp/drmtree"
cp "$R/drm-test" "$R/kwin_wayland"
run() { prog=$1; shift; env -i PATH=/usr/bin:/bin HOME=/root BOX_ROOT="$R" BOX_LD="$PWD/out/libboxld.so" BOX_BINDS=/dev:/proc:/sys BOX_CWD=/root "$@" out/libboxld.so "$prog"; }
echo "=== plain guest (drm-test): fd says 0:0"
run /drm-test BOX_DRM="$R/tmp/drmtree" BOX_TRACE="$R/tmp/trace" BOX_TRACE_ALL=1; PLAIN=$?
echo "--- sysfs and dev paths the guest asked for (pid syscall result path)"
grep -aE " /(sys|dev)/" "$R/tmp/trace" | head -40
echo "=== same binary named kwin_wayland: fd keeps the real 226:128"
run /kwin_wayland BOX_DRM="$R/tmp/drmtree"; KWIN=$?
echo "=== without BOX_DRM (must fail)"
run /drm-test; WITHOUT=$?
echo "plain: $PLAIN  kwin: $KWIN  without: $WITHOUT"
[ "$PLAIN" = 0 ] && [ "$KWIN" = 0 ] && [ "$WITHOUT" != 0 ]