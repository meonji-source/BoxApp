#!/bin/sh
# Written by Box; edits are overwritten at the next start.
# Starts KDE Plasma inside Box's own screen. KWin runs as a nested compositor, drawn in software, and
# Plasma runs inside KWin. Logs: /tmp/dbus.log /tmp/kwin.log /tmp/sycoca.log /tmp/plasma.log
RT="${XDG_RUNTIME_DIR:-/tmp}"
HOST="$WAYLAND_DISPLAY"
rm -f "$RT/wayland-1" "$RT/wayland-1.lock" /tmp/box-bus

# Plasma needs a session bus. The default one never answers under proot (the user ids it checks differ),
# so this one accepts anonymous logins. It only listens on a socket inside this system.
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
export DBUS_SESSION_BUS_ADDRESS=unix:path=/tmp/box-bus

# KWin in software mode: Box's compositor has no linux-dmabuf, so KWin cannot use the GPU nested.
KWIN_COMPOSE=Q kwin_wayland --wayland-display "$HOST" --socket wayland-1 >/tmp/kwin.log 2>&1 &
KWIN=$!
i=0
while [ ! -S "$RT/wayland-1" ] && [ $i -lt 60 ]; do sleep 1; i=$((i + 1)); done
if [ ! -S "$RT/wayland-1" ]; then
  echo "KWin did not start. /tmp/kwin.log says:"
  tail -20 /tmp/kwin.log
  exit 1
fi

export WAYLAND_DISPLAY=wayland-1 XDG_MENU_PREFIX=plasma- XDG_CURRENT_DESKTOP=KDE XDG_SESSION_DESKTOP=KDE
export QT_QPA_PLATFORM=wayland QT_QUICK_BACKEND=software
kbuildsycoca6 >/tmp/sycoca.log 2>&1
plasmashell >/tmp/plasma.log 2>&1 &
foot >/tmp/foot.log 2>&1 &
wait $KWIN
