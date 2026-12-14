#!/bin/sh
# The stand-in GPU in boxld (BOX_DRM): libdrm's lookups and the DRM ioctls answered on syscalls, with no LD_PRELOAD. Compiled
# against Alpine's libdrm, run as the guest's own program under boxld; a second run without BOX_DRM must fail (the node is absent).
set -u
docker rm -f drm >/dev/null 2>&1
docker run --name drm -v "$PWD/tests/boxld:/t:ro" arm64v8/alpine:3.22 sh -c 'apk add -q --no-cache gcc musl-dev libdrm-dev >/dev/null && gcc -O1 -I/usr/include/libdrm -o /drm-test /t/drm-test.c -ldrm' || { echo "build failed"; exit 1; }
R=$(mktemp -d); docker export drm | tar -x -C "$R"
chmod 755 out/libboxld.so
mkdir -p "$R/tmp" "$R/root"; chmod 1777 "$R/tmp"
sh tools/boxroot/drmtree.sh "$R/tmp/drmtree"
run() { env -i PATH=/usr/bin:/bin HOME=/root BOX_ROOT="$R" BOX_LD="$PWD/out/libboxld.so" BOX_BINDS=/dev:/proc:/sys BOX_CWD=/root "$@" out/libboxld.so /drm-test; }
echo "=== with BOX_DRM"; run BOX_DRM="$R/tmp/drmtree" BOX_TRACE="$R/tmp/trace" BOX_TRACE_ALL=1; WITH=$?
echo "--- sysfs and dev paths the guest asked for (pid syscall result path)"; grep -aE " /(sys|dev)/" "$R/tmp/trace" | head -40
echo "=== without BOX_DRM (must fail)"; run; WITHOUT=$?
echo "with: $WITH  without: $WITHOUT"
[ "$WITH" = 0 ] && [ "$WITHOUT" != 0 ]
