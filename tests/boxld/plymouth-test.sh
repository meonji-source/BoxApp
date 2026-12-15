#!/bin/sh
# The spike behind the Plymouth boot splash: does the distro's own plymouthd draw its bgrt theme into boxld's stand-in /dev/fb0?
# Informational: it prints what Plymouth logged and how many framebuffer bytes it wrote. The job that runs it may fail without failing the build.
set -u
docker rm -f ply >/dev/null 2>&1
docker run --name ply arm64v8/alpine:3.22 sh -c 'apk add -q --no-cache plymouth plymouth-themes >/dev/null 2>&1; apk info -L plymouth plymouth-themes 2>/dev/null | grep -E "plymouthd$|plymouth$|bgrt|spinner" | head -20; ls /usr/share/plymouth/themes 2>&1 | head -20' || { echo "install failed"; exit 1; }
R=$(mktemp -d); docker export ply | tar -x -C "$R"
chmod 755 out/libboxld.so
mkdir -p "$R/tmp" "$R/root" "$R/run/plymouth" "$R/etc/plymouth" "$R/var/log"; chmod 1777 "$R/tmp"
printf '[Daemon]\nTheme=bgrt\nShowDelay=0\nDeviceTimeout=2\n' > "$R/etc/plymouth/plymouthd.conf"
# a 1280x800 screen with the logo (a 2x2 test picture here) in the middle
sh tools/boxroot/fbtree.sh "$R/tmp/splash" 1280 800 "" 600 380
run() { env -i PATH=/usr/sbin:/usr/bin:/sbin:/bin HOME=/root BOX_ROOT="$R" BOX_LD="$PWD/out/libboxld.so" BOX_BINDS=/dev:/proc:/sys BOX_CWD=/root BOX_FB="$R/tmp/splash" "$@"; }
SH() { run out/libboxld.so /bin/sh -c "$1"; }
echo "=== control: plain container, no boxld"
docker run --rm arm64v8/alpine:3.22 sh -c 'apk add -q --no-cache plymouth >/dev/null 2>&1; plymouthd --mode=boot --no-daemon >/tmp/c.out 2>&1 & sleep 2; plymouth --ping; echo "control ping: $?"' 2>&1 | tail -5
echo "=== plymouthd"
SH 'plymouthd --mode=boot --no-daemon --debug --debug-file=/tmp/plymouth.log --kernel-command-line="plymouth.ignore-udev splash" >/tmp/plymouthd.out 2>&1 & P=$!; sleep 2; echo "unix sockets:"; grep -i plymouth /proc/net/unix;  grep -E "State|Name" /proc/$P/status; echo "syscall: $(cat /proc/$P/syscall 2>&1)"; echo "wchan: $(cat /proc/$P/wchan 2>&1)"; ls -l /proc/$P/fd 2>&1 | head -20; kill -0 $P 2>/dev/null && echo "plymouthd running" || { wait $P; echo "plymouthd exited: $?"; }; plymouth --ping; echo "ping: $?"; plymouth show-splash; echo "show-splash: $?"; sleep 4; plymouth update --status=booting; plymouth --ping; echo "alive: $?"; sleep 2; plymouth quit; echo "quit: $?"; sleep 1'
echo "=== traced client ping against a second daemon"
env -i PATH=/usr/sbin:/usr/bin:/sbin:/bin HOME=/root BOX_ROOT="$R" BOX_LD="$PWD/out/libboxld.so" BOX_BINDS=/dev:/proc:/sys BOX_CWD=/root BOX_TRACE="$R/daemon.trace" BOX_TRACE_ALL=1 out/libboxld.so /usr/sbin/plymouthd --mode=boot --no-daemon --kernel-command-line="plymouth.ignore-udev splash" >/dev/null 2>&1 & D=$!; sleep 2
env -i PATH=/usr/sbin:/usr/bin:/sbin:/bin HOME=/root BOX_ROOT="$R" BOX_LD="$PWD/out/libboxld.so" BOX_BINDS=/dev:/proc:/sys BOX_CWD=/root BOX_TRACE="$R/ping.trace" BOX_TRACE_ALL=1 out/libboxld.so /usr/bin/plymouth --ping; echo "traced ping rc=$?"
kill $D 2>/dev/null
ls -l "$R"/*.trace; echo "--- client trace (last 40)"; tail -40 "$R/ping.trace" | cut -c1-200; echo "--- daemon trace (last 40)"; tail -40 "$R/daemon.trace" | cut -c1-200
echo "--- plymouthd output"; cat "$R/tmp/plymouthd.out" 2>/dev/null | head -30
echo "--- plymouth log (tail)"; tail -60 "$R/tmp/plymouth.log" 2>/dev/null
NZ=$(tr -d '\0' < "$R/tmp/splash/fb0" | wc -c)
echo "non-zero bytes in the framebuffer: $NZ of $((1280 * 800 * 4))"
[ "$NZ" -gt 0 ]
