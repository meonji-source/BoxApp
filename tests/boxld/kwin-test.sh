#!/bin/sh
# KWin under boxld against KWin plain, same Alpine system, real arm64. Informational: it is how we find what boxld does differently.
set -u
docker rm -f kw >/dev/null 2>&1
docker run --name kw -v "$PWD/tests/boxld:/t" arm64v8/alpine:3.22 sh -c 'apk add --no-cache kwin dbus gcc musl-dev qt6-qtbase >/dev/null 2>&1; apk info -e kwin; gcc -O1 /t/probe-qt.c -o /probe-qt'
docker commit kw kwimg >/dev/null
R=$(mktemp -d); docker export kw | tar -x -C "$R"
chmod 755 out/libboxld.so
mkdir -p "$R/tmp/rt" "$R/root"; chmod 700 "$R/tmp/rt"
ARGS="--virtual --socket kt --no-lockscreen --no-global-shortcuts"
echo "=================== qt prefix probe: plain"
docker run --rm kwimg /probe-qt
echo "=================== qt prefix probe: boxld"
env -i PATH=/usr/bin:/bin BOX_ROOT="$R" BOX_LD="$PWD/out/libboxld.so" BOX_BINDS=/dev:/proc:/sys BOX_CWD=/root out/libboxld.so /probe-qt
echo "=================== baseline: plain, no boxld"
docker run --rm -e XDG_RUNTIME_DIR=/tmp/rt -e KWIN_COMPOSE=Q -e QT_DEBUG_PLUGINS=1 kwimg sh -c "mkdir -p /tmp/rt; chmod 700 /tmp/rt; timeout 12 kwin_wayland $ARGS 2>&1 | head -40"
echo "=================== under boxld"
env -i PATH=/usr/sbin:/usr/bin:/sbin:/bin HOME=/root XDG_RUNTIME_DIR=/tmp/rt KWIN_COMPOSE=Q QT_DEBUG_PLUGINS=1 \
  BOX_ROOT="$R" BOX_LD="$PWD/out/libboxld.so" BOX_BINDS=/dev:/proc:/sys BOX_CWD=/root BOX_TRACE="$R/tmp/trace.txt" \
  timeout 12 out/libboxld.so /bin/sh -c "kwin_wayland $ARGS 2>&1 | head -40"
echo "=================== boxld trace (failures other than library search)"
grep -v " 56 -2 /lib/\| 56 -2 /usr/local/lib/\| 56 -2 /opt/" "$R/tmp/trace.txt" 2>/dev/null | tail -40
