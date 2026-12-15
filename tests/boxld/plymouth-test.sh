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
# the daemon, a client round trip, and what ended up in the framebuffer; $1 = name, $2 = extra BOX_BINDS, $3 = extra plymouthd arguments
try() {
    name=$1; xb=$2; shift 2
    rm -f "$R/tmp/splash/fb0"; sh tools/boxroot/fbtree.sh "$R/tmp/splash" 1280 800 "" 600 380
    echo "=== variant: $name"
    env -i PATH=/usr/sbin:/usr/bin:/sbin:/bin HOME=/root BOX_ROOT="$R" BOX_LD="$PWD/out/libboxld.so" BOX_BINDS=/dev:/proc:/sys$xb BOX_CWD=/root BOX_FB="$R/tmp/splash" \
        out/libboxld.so /bin/sh -c 'plymouthd --mode=boot --no-daemon --debug --debug-file=/tmp/p.log --kernel-command-line="plymouth.ignore-udev splash" '"$*"' >/tmp/p.out 2>&1 & sleep 2; plymouth show-splash; echo "show-splash: $?"; plymouth update --status=booting; sleep 3; plymouth quit; echo "quit: $?"; sleep 1'
    grep -hE "device-manager|renderer|displays|splash" "$R/tmp/p.log" "$R/tmp/p.out" 2>/dev/null | grep -v "freeing\|deactivating\|unloading" | cut -c1-200 | head -25
    NZ=$(tr -d '\0' < "$R/tmp/splash/fb0" | wc -c); echo "non-zero bytes in the framebuffer: $NZ of $((1280 * 800 * 4))"
    [ "$NZ" -gt 0 ] && OK=1
}
OK=0
: > "$R/empty"
try "default" ""
try "no consoles listed" ":/sys/class/tty/console/active=$R/empty"
try "no consoles, --tty=/dev/null" ":/sys/class/tty/console/active=$R/empty" "--tty=/dev/null"
printf 'tty0\n' > "$R/tty0"
try "console tty0 only" ":/sys/class/tty/console/active=$R/tty0"
[ "$OK" = 1 ]
