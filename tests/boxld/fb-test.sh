#!/bin/sh
# The stand-in framebuffer in boxld (BOX_FB): fbdev ioctls, a shared mapping and the bgrt files, with no LD_PRELOAD. A second run
# without BOX_FB must fail (there is no /dev/fb0 then). The pixels the guest wrote must show in the host file.
set -u
docker rm -f fb >/dev/null 2>&1
docker run --name fb -v "$PWD/tests/boxld:/t:ro" arm64v8/alpine:3.22 sh -c 'apk add -q --no-cache gcc musl-dev linux-headers >/dev/null && gcc -O1 -o /fb-test /t/fb-test.c' || { echo "build failed"; exit 1; }
R=$(mktemp -d); docker export fb | tar -x -C "$R"
chmod 755 out/libboxld.so
mkdir -p "$R/tmp" "$R/root"; chmod 1777 "$R/tmp"
sh tools/boxroot/fbtree.sh "$R/tmp/splash" 64 32 "" 24 12
run() { env -i PATH=/usr/bin:/bin HOME=/root BOX_ROOT="$R" BOX_LD="$PWD/out/libboxld.so" BOX_BINDS=/dev:/proc:/sys BOX_CWD=/root "$@" out/libboxld.so /fb-test; }
echo "=== with BOX_FB"; run BOX_FB="$R/tmp/splash"; WITH=$?
echo "first pixel in the host file: $(od -An -tx4 -N4 "$R/tmp/splash/fb0")  (want 00112233)"
LAST=$(od -An -tx4 -j $((64 * 32 * 4 - 4)) -N4 "$R/tmp/splash/fb0"); echo "last pixel: $LAST (want 00445566)"
echo "=== without BOX_FB (must fail)"; run; WITHOUT=$?
echo "with: $WITH  without: $WITHOUT"
[ "$WITH" = 0 ] && [ "$WITHOUT" != 0 ] && od -An -tx4 -N4 "$R/tmp/splash/fb0" | grep -q 00112233 && echo "$LAST" | grep -q 00445566
