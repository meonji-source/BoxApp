#!/bin/sh
# KWin under boxld against KWin plain, same Alpine system, real arm64. Informational: it is how we find what boxld does differently.
set -u
docker rm -f kw >/dev/null 2>&1
docker run --name kw -v "$PWD/tests/boxld:/t" arm64v8/alpine:3.22 sh -c 'apk add --no-cache kwin dbus gcc musl-dev qt6-qtbase xwayland xkbcomp xdpyinfo wayland-dev wayland-libs-client >/dev/null 2>&1; apk info -e kwin; gcc -O1 /t/probe-qt.c -o /probe-qt; wayland-scanner client-header /usr/share/wayland/wayland.xml /tmp/wl-core.h; wayland-scanner client-header /t/zwlr_screencopy_manager_v1.xml /tmp/sc.h; wayland-scanner private-code /t/zwlr_screencopy_manager_v1.xml /tmp/sc-code.c; wayland-scanner client-header /t/xdg-shell.xml /tmp/xdg.h; wayland-scanner private-code /t/xdg-shell.xml /tmp/xdg-code.c; gcc -I/tmp -O1 /t/framestat.c -o /framestat -lwayland-client'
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
docker run --rm -e XDG_RUNTIME_DIR=/tmp/rt -e KWIN_COMPOSE=Q kwimg sh -c "mkdir -p /tmp/rt; chmod 700 /tmp/rt; timeout 12 kwin_wayland $ARGS >/tmp/k.log 2>&1; echo exit \$?; grep -v '^qt.core\|^{\|^}\|^ \|^\$' /tmp/k.log | head -25; ls -l /tmp/rt"
echo "=================== under boxld"
env -i PATH=/usr/sbin:/usr/bin:/sbin:/bin HOME=/root XDG_RUNTIME_DIR=/tmp/rt KWIN_COMPOSE=Q \
  BOX_ROOT="$R" BOX_LD="$PWD/out/libboxld.so" BOX_BINDS=/dev:/proc:/sys BOX_CWD=/root BOX_TRACE="$R/tmp/trace.txt" \
  out/libboxld.so /bin/sh -c "timeout 12 kwin_wayland $ARGS >/tmp/k.log 2>&1; echo exit \$?; grep -v '^qt.core\|^{\|^}\|^ \|^\$' /tmp/k.log | head -25; ls -l /tmp/rt"
echo "=================== framestat: plain (KWin's output must change while a client animates)"
docker run --rm -e XDG_RUNTIME_DIR=/tmp/rt -e KWIN_COMPOSE=Q kwimg sh -c "mkdir -p /tmp/rt; chmod 700 /tmp/rt; kwin_wayland $ARGS >/tmp/k.log 2>&1 & i=0; while [ ! -S /tmp/rt/kt ] && [ \$i -lt 20 ]; do sleep 1; i=\$((i+1)); done; WAYLAND_DISPLAY=kt /framestat 8; echo framestat exit \$?; pkill kwin_wayland; rm -f /tmp/rt/kt; true"
echo "=================== framestat: under boxld (same check, inside the guest)"
env -i PATH=/usr/sbin:/usr/bin:/sbin:/bin HOME=/root XDG_RUNTIME_DIR=/tmp/rt KWIN_COMPOSE=Q \
  BOX_ROOT="$R" BOX_LD="$PWD/out/libboxld.so" BOX_BINDS=/dev:/proc:/sys BOX_CWD=/root \
  out/libboxld.so /bin/sh -c "kwin_wayland $ARGS >/tmp/k2.log 2>&1 & i=0; while [ ! -S /tmp/rt/kt ] && [ \$i -lt 20 ]; do sleep 1; i=\$((i+1)); done; WAYLAND_DISPLAY=kt /framestat 8; echo framestat exit \$?; pkill kwin_wayland; rm -f /tmp/rt/kt; true"
echo "=================== boxld trace (failures other than library search)"
grep -v " 56 -2 /lib/\| 56 -2 /usr/local/lib/\| 56 -2 /opt/" "$R/tmp/trace.txt" 2>/dev/null | tail -40
echo "=================== Xwayland under boxld (informational)"
env -i PATH=/usr/sbin:/usr/bin:/sbin:/bin HOME=/root XDG_RUNTIME_DIR=/tmp/rt KWIN_COMPOSE=Q \
  BOX_ROOT="$R" BOX_LD="$PWD/out/libboxld.so" BOX_BINDS=/dev:/proc:/sys BOX_CWD=/root \
  out/libboxld.so /bin/sh -c "mkdir -p /tmp/.X11-unix; chmod 1777 /tmp/.X11-unix; (kwin_wayland --xwayland $ARGS >/tmp/kx.log 2>&1 &) ; sleep 8; ls -l /tmp/.X11-unix; DISPLAY=:0 timeout 10 xdpyinfo 2>&1 | head -12; echo '--- kwin log'; grep -i 'xwayland\|x11' /tmp/kx.log | head -10; pkill kwin_wayland; true"
