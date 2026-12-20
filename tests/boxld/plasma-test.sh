#!/bin/sh
# Plasma's own session (startplasma-wayland) under boxld, nested in a KWin that has no screen (--virtual), the way Box nests it in the
# Android compositor. Informational: it is how we look for what makes plasma_session wait (on the device plasmashell never starts).
# Differences from the device: a real dbus-daemon instead of Box's own bus, no GPU, no Android kernel/SELinux rules.
set -u
docker rm -f pl >/dev/null 2>&1
docker run --name pl -v "$PWD/tests/boxld:/t" arm64v8/alpine:3.22 sh -c 'apk add --no-cache plasma-desktop plasma-workspace kwin dbus xwayland xkbcomp wayland wl-clipboard wayland-utils xclip gcc musl-dev wayland-dev wayland-libs-client >/dev/null 2>&1; apk info -e plasma-workspace kwin; ls /usr/bin | grep -E "^(startplasma|plasma_session|ksmserver|kded6|kcminit|plasmashell|kwin_wayland)"; wayland-scanner client-header /usr/share/wayland/wayland.xml /tmp/wl-core.h; wayland-scanner client-header /t/zwlr_screencopy_manager_v1.xml /tmp/sc.h; wayland-scanner private-code /t/zwlr_screencopy_manager_v1.xml /tmp/sc-code.c; wayland-scanner client-header /t/xdg-shell.xml /tmp/xdg.h; wayland-scanner private-code /t/xdg-shell.xml /tmp/xdg-code.c; gcc -I/tmp -O1 /t/framestat.c -o /framestat -lwayland-client'
R=$(mktemp -d); docker export pl | tar -x -C "$R"
chmod 755 out/libboxld.so
mkdir -p "$R/tmp/rt" "$R/root" "$R/nb"; chmod 700 "$R/tmp/rt"
cp out/libboxgbm.so out/libboxfs.so "$R/nb/" 2>/dev/null; ls "$R/nb"
cp app/src/main/assets/box/clipboard.sh "$R/tmp/clipboard.sh"
cat > "$R/tmp/inner.sh" <<'IN'
export HOME=/root XDG_RUNTIME_DIR=/tmp/rt PATH=/usr/sbin:/usr/bin:/sbin:/bin
export XDG_MENU_PREFIX=plasma- XDG_CURRENT_DESKTOP=KDE XDG_SESSION_DESKTOP=KDE XDG_SESSION_TYPE=wayland KWIN_COMPOSE=Q QT_QPA_PLATFORM=wayland
export QT_LOGGING_RULES="org.kde.startup.debug=true;org.kde.plasma.session.debug=true"
# the same bus Box uses (start-kde.sh): anonymous logins, because the usual user-id check fails under a loader like boxld
cat > /tmp/box-dbus.conf <<'CONF'
<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN" "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">
<busconfig>
  <type>session</type>
  <listen>unix:path=/tmp/box-bus</listen>
  <auth>ANONYMOUS</auth>
  <allow_anonymous/>
  <standard_session_servicedirs/>
  <policy context="default">
    <allow send_destination="*" eavesdrop="true"/>
    <allow eavesdrop="true"/>
    <allow own="*"/>
  </policy>
</busconfig>
CONF
dbus-daemon --config-file=/tmp/box-dbus.conf --nofork --nopidfile >/tmp/dbus.log 2>&1 &
sleep 2
export DBUS_SESSION_BUS_ADDRESS=unix:path=/tmp/box-bus DBUS_SYSTEM_BUS_ADDRESS=unix:path=/tmp/box-bus
echo "bus: $(ls -l /tmp/box-bus 2>&1)"; cat /tmp/dbus.log
# as on the device: the early kcminit steps are skipped
for kp in kcminit_startup kcminit; do mv /usr/bin/$kp /usr/bin/$kp.real 2>/dev/null; printf '#!/bin/sh\nexit 0\n' > /usr/bin/$kp; chmod 755 /usr/bin/$kp; done
mkdir -p /tmp/.X11-unix; chmod 1777 /tmp/.X11-unix
kwin_wayland --virtual --socket host --no-lockscreen --no-global-shortcuts >/tmp/host-kwin.log 2>&1 &
i=0; while [ ! -S /tmp/rt/host ] && [ $i -lt 20 ]; do sleep 1; i=$((i+1)); done
echo "host compositor socket after ${i}s: $(ls /tmp/rt)"
export WAYLAND_DISPLAY=host
# MODE=pre: the stand-in libraries Box preloads into everything in the session (GPU stand-in and the stat cache), as start-kde.sh does
[ "${MODE:-plain}" = pre ] && { export KWIN_WAYLAND_NO_PERMISSION_CHECKS=1; echo "KWIN_WAYLAND_NO_PERMISSION_CHECKS=1"; export LD_PRELOAD="/nb/libboxgbm.so /nb/libboxfs.so" MOZ_DRM_DEVICE=/dev/null; echo "preloading: $LD_PRELOAD"; }
kded6 >/tmp/kded6.log 2>&1 &
sleep 2
startplasma-wayland >/tmp/startplasma.log 2>&1 &
SP=$!
t=0
while [ $t -lt 150 ]; do
  kill -0 $SP 2>/dev/null || { echo "startplasma-wayland ended after ${t}s"; break; }
  if pidof plasmashell >/dev/null 2>&1; then echo "PLASMASHELL UP after ${t}s"; break; fi
  sleep 5; t=$((t+5))
  [ $((t % 30)) -eq 0 ] && echo "waiting ${t}s: $(ps -eo comm | grep -E 'plasma|ksm|kwin|kded' | sort | uniq -c | tr -s ' ' | tr '\n' ';')"
done
if pidof plasmashell >/dev/null 2>&1; then
  sleep 15
  echo "--- ICE dir (ksmserver's session sockets)"; ls -la /tmp/.ICE-unix 2>&1 | head -5
  echo "--- clipboard round trip through Klipper (what box-clipboard does)"
  KL="--session --dest=org.kde.klipper /klipper"
  dbus-send --print-reply=literal $KL org.freedesktop.DBus.Introspectable.Introspect 2>&1 | grep -o 'method name="[A-Za-z]*"' | tr '\n' ' '; echo
  echo "klipper answers before: [$(dbus-send --print-reply=literal $KL org.kde.klipper.klipper.getClipboardContents 2>&1 | od -c | head -2 | tr '\n' ' ')]"
  dbus-send $KL org.kde.klipper.klipper.setClipboardContents "string:hello from android"; echo "set: exit $?"
  sleep 1
  echo "get after set: [$(dbus-send --print-reply=literal $KL org.kde.klipper.klipper.getClipboardContents 2>&1 | od -c | head -3 | tr '\n' ' ')]"
  echo "history item 0: [$(dbus-send --print-reply=literal $KL org.kde.klipper.klipper.getClipboardHistoryItem int32:0 2>&1 | head -2 | tr '\n' ' ')]"
  WS=$(ls /tmp/rt | grep '^wayland-' | grep -v lock | head -1); echo "KWin's own socket: [$WS] (all: $(ls /tmp/rt | tr '\n' ' '))"
  echo "--- framestat: the session's output must change while a client animates"
  WAYLAND_DISPLAY=$WS timeout 30 /framestat 10; echo "framestat exit $?"
  echo "clipboard globals KWin offers: $(WAYLAND_DISPLAY=$WS wayland-info 2>&1 | grep -iE 'data_control|data_device_manager|primary_selection' | sed 's/.*interface: //' | tr -d "'" | cut -c1-60 | tr '\n' ';')"
  echo "wl-copy as a client, then Klipper's view:"
  (echo "from the desktop" | WAYLAND_DISPLAY=$WS wl-copy >/tmp/wlc.log 2>&1 &); sleep 2; cat /tmp/wlc.log
  echo "  klipper getClipboardContents: [$(dbus-send --print-reply=literal $KL org.kde.klipper.klipper.getClipboardContents 2>&1 | head -2 | tr '\n' ' ')]"
  echo "  klipper history 0: [$(dbus-send --print-reply=literal $KL org.kde.klipper.klipper.getClipboardHistoryItem int32:0 2>&1 | head -2 | tr '\n' ' ')]"
  # An ordinary program (not a data-control one) reads the clipboard through KWin's own selection. X11 programs do that via Xwayland.
  XA=$(ps -eo args | grep -o -- '-auth [^ ]*' | head -1 | cut -d' ' -f2); XD=$(ls /tmp/.X11-unix 2>/dev/null | head -1 | sed 's/^X/:/')
  echo "ordinary-client check: Xwayland display [$XD] cookie [$XA]"
  echo "  copied with wl-copy; xclip (an X11 program via Xwayland) reads: [$(DISPLAY=$XD XAUTHORITY=$XA timeout 6 xclip -o -selection clipboard 2>&1 | head -c 60)]"
  (printf 'set by an X11 program' | DISPLAY=$XD XAUTHORITY=$XA xclip -i -selection clipboard >/dev/null 2>&1 &); sleep 2
  echo "  copied with xclip; wl-paste reads: [$(WAYLAND_DISPLAY=$WS timeout 5 wl-paste -n 2>&1 | head -c 60)]"
  (echo "from the desktop" | WAYLAND_DISPLAY=$WS wl-copy >/dev/null 2>&1 &); sleep 2
  echo "klipper set, then wl-paste (what a desktop app would receive):"
  dbus-send $KL org.kde.klipper.klipper.setClipboardContents "string:hello from android"; sleep 2
  echo "  wl-paste: [$(WAYLAND_DISPLAY=$WS timeout 5 wl-paste -n 2>&1 | head -2)]"
  pkill wl-copy 2>/dev/null
  echo "--- box-clipboard (assets/box/clipboard.sh) end to end; Android's side is played by the two files"
  mkdir -p /tmp/box-wayland; rm -f /tmp/box-wayland/box-clip-*
  BOX_KWIN_SOCK=$WS sh /tmp/clipboard.sh >/tmp/clip.log 2>&1 &
  sleep 5
  printf 'hello from android' > /tmp/box-wayland/box-clip-in; sleep 3
  echo "  android -> desktop: wl-paste gives [$(WAYLAND_DISPLAY=$WS timeout 5 wl-paste -n 2>&1 | head -2)]"
  echo "  android -> desktop, read by an ORDINARY client (xclip on Xwayland): [$(DISPLAY=$XD XAUTHORITY=$XA timeout 6 xclip -o -selection clipboard 2>&1 | head -c 60)]"
  printf 'h\303\251llo \342\234\223' > /tmp/box-wayland/box-clip-in; sleep 3
  echo "  with non-ASCII text: ordinary client reads [$(DISPLAY=$XD XAUTHORITY=$XA timeout 6 xclip -o -selection clipboard 2>&1 | head -c 60)], wl-paste reads [$(WAYLAND_DISPLAY=$WS timeout 5 wl-paste -n 2>&1 | head -c 60)]"
  (printf 'typed on the desktop' | WAYLAND_DISPLAY=$WS wl-copy >/dev/null 2>&1 &); sleep 3
  echo "  desktop -> android: box-clip-out holds [$(cat /tmp/box-wayland/box-clip-out 2>&1 | head -c 80)]"
  (printf '\211PNG\r\n\032\n\000\000\000\rIHDR' | WAYLAND_DISPLAY=$WS wl-copy -t image/png >/dev/null 2>&1 &); sleep 3
  echo "  after copying a picture, box-clip-out still holds [$(cat /tmp/box-wayland/box-clip-out 2>&1 | head -c 80)] (must not be picture bytes)"
  echo "  offered types: [$(WAYLAND_DISPLAY=$WS timeout 5 wl-paste -l 2>&1 | tr '\n' ' ')]"
  echo "  wl-paste -n: [$(WAYLAND_DISPLAY=$WS timeout 5 wl-paste -n 2>&1 | head -c 60)]"
  echo "  wl-paste -n -t text/plain: [$(WAYLAND_DISPLAY=$WS timeout 5 wl-paste -n -t text/plain 2>&1 | head -c 60)] exit $?"
  echo "  wl-paste -n -t text: [$(WAYLAND_DISPLAY=$WS timeout 5 wl-paste -n -t text 2>&1 | head -c 60)]"
  echo "  bridge log:"; sed 's/^/    /' /tmp/clip.log | head -8
  pkill -f clipboard.sh 2>/dev/null; pkill wl-copy 2>/dev/null
fi
echo "--- processes"; ps -eo pid,ppid,etime,args | grep -E "plasma|ksmserver|ksplash|kwin|kded|kcminit|Xwayland" | grep -v grep | cut -c1-150
echo "--- startup log"; grep -v XSERV /tmp/startplasma.log | grep -E "org\.kde|ksmserver|plasmashell|rror|arning" | head -40
echo "--- D-Bus names"; dbus-send --session --print-reply=literal --dest=org.freedesktop.DBus /org/freedesktop/DBus org.freedesktop.DBus.ListNames 2>&1 | tr ' ' '\n' | grep -v '^:' | sort | tr '\n' ' '
echo "--- on-demand D-Bus services: does the bus let the session hand them its environment, and what do they get?"
dbus-update-activation-environment TESTVAR=1 >/tmp/u.log 2>&1; echo "  dbus-update-activation-environment exit $? : $(head -c 200 /tmp/u.log)"
dbus-send --session --print-reply=literal --dest=org.freedesktop.DBus /org/freedesktop/DBus org.freedesktop.DBus.StartServiceByName string:org.kde.Shutdown uint32:0 2>&1 | head -2 | sed 's/^/  start org.kde.Shutdown: /'
sleep 3
P=$(pgrep -f "plasma-shutdown" | head -1); echo "  plasma-shutdown pid: ${P:-none}"
[ -n "$P" ] && tr '\0' '\n' < /proc/$P/environ | grep -E "^(WAYLAND_DISPLAY|DISPLAY|XDG_RUNTIME_DIR|TESTVAR|LD_PRELOAD|QT_QPA_PLATFORM)=" | sed 's/^/    its env: /'
echo "  (this shell has WAYLAND_DISPLAY=$WAYLAND_DISPLAY DISPLAY=$DISPLAY)"
echo "--- org.kde.Shutdown.logout (what the Log Out button ends in)"
dbus-send --session --print-reply --dest=org.kde.Shutdown /Shutdown org.kde.Shutdown.logout 2>&1 | head -3 | sed 's/^/  /'
i=0; while [ $i -lt 8 ]; do i=$((i + 1)); sleep 3; pgrep -f startplasma-wayland >/dev/null || break; done
echo "  after $((i * 3)) s: startplasma-wayland $(pgrep -f startplasma-wayland >/dev/null && echo STILL-RUNNING || echo ended), plasma_session $(pgrep -f plasma_session >/dev/null && echo STILL-RUNNING || echo ended), ksmserver $(pgrep -f ksmserver >/dev/null && echo STILL-RUNNING || echo ended), plasmashell $(pgrep -f plasmashell >/dev/null && echo STILL-RUNNING || echo ended)"
grep -v kwin_core /tmp/startplasma.log | tail -14 | cut -c1-200 | sed 's/^/    log: /'
echo; pkill -KILL startplasma-wayland plasma_session ksmserver plasmashell kwin_wayland kwin_wayland_wrapper kded6 Xwayland dbus-daemon 2>/dev/null; rm -f /tmp/box-bus /tmp/.X11-unix/X* /tmp/.X*-lock /tmp/rt/*; true
IN
for MODE in plain pre; do
  echo "=================== session under boxld, MODE=$MODE"
  env -i PATH=/usr/sbin:/usr/bin:/sbin:/bin HOME=/root MODE=$MODE BOX_ROOT="$R" BOX_LD="$PWD/out/libboxld.so" BOX_BINDS=/dev:/proc:/sys BOX_CWD=/root \
    timeout 240 out/libboxld.so /bin/sh /tmp/inner.sh
  echo "exit $?"
  # everything the first run left behind (process names are cut to 15 letters, so pkill by name inside missed them)
  pkill -KILL -f 'libboxld.so --exec' 2>/dev/null; sleep 2
  rm -rf "$R"/tmp/box-bus "$R"/tmp/.X11-unix "$R"/tmp/.X*-lock "$R"/tmp/rt/* "$R"/tmp/startplasma.log "$R"/tmp/host-kwin.log 2>/dev/null
done
