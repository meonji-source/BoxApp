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
# The portal service cannot authenticate under proot ("Error sending credentials") and only delays startup.
mkdir -p /usr/local/share/dbus-1/services
printf '[D-BUS Service]\nName=org.freedesktop.portal.Desktop\nExec=/bin/false\n' > /usr/local/share/dbus-1/services/org.freedesktop.portal.Desktop.service
dbus-daemon --config-file=/tmp/box-dbus.conf --nofork --nopidfile >/tmp/dbus.log 2>&1 &
sleep 2
# Plasma's shutdown/logout code talks to logind on the "system" bus. There is none here, so this same bus plays that role
# and /nb/libboxlogin1.so (tools/boxlogin1) answers as org.freedesktop.login1; power off / reboot end the session.
export DBUS_SYSTEM_BUS_ADDRESS=unix:path=/tmp/box-bus
if [ -x /nb/libboxlogin1.so ]; then
  /nb/libboxlogin1.so >/tmp/login1.log 2>&1 &
  i=0; while ! grep -q ready /tmp/login1.log 2>/dev/null && [ $i -lt 20 ]; do sleep 0.25; i=$((i + 1)); done
fi
export DBUS_SESSION_BUS_ADDRESS=unix:path=/tmp/box-bus

# KWin draws on the GPU when it can. Box's compositor offers linux-dmabuf and /nb/libboxgbm.so makes GBM allocate its
# frames from Box (see tools/boxgbm), so nothing in KWin is patched. If KWin dies at start, it is started again in software.
# libboxfs answers repeated stat/access/readlink calls on read-only system paths from a short cache: under proot each
# one is a ptrace stop, and Plasma and KWin issue thousands a second. Set ~/.box-nocache to leave it out.
FS=""
[ -f /nb/libboxfs.so ] && [ ! -e "$HOME/.box-nocache" ] && FS=/nb/libboxfs.so
start_kwin() {
  rm -f "$RT/wayland-1" "$RT/wayland-1.lock"
  if [ "$1" = gpu ]; then
    LD_PRELOAD="/nb/libboxgbm.so $FS" LD_LIBRARY_PATH=/opt/mesa/lib VK_ICD_FILENAMES=/opt/turnip/icd.json \
    MESA_LOADER_DRIVER_OVERRIDE=zink GALLIUM_DRIVER=zink KWIN_COMPOSE=O2 \
    MESA_EXTENSION_OVERRIDE="-GL_ARB_timer_query -GL_EXT_timer_query -GL_EXT_disjoint_timer_query" \
      kwin_wayland --wayland-display "$HOST" --socket wayland-1 >/tmp/kwin.log 2>&1 &
  else
    LD_PRELOAD="$FS" KWIN_COMPOSE=Q kwin_wayland --wayland-display "$HOST" --socket wayland-1 >/tmp/kwin.log 2>&1 &
  fi
  KWIN=$!
  i=0
  while [ ! -S "$RT/wayland-1" ] && [ $i -lt 60 ] && kill -0 $KWIN 2>/dev/null; do sleep 1; i=$((i + 1)); done
  [ -S "$RT/wayland-1" ] && kill -0 $KWIN 2>/dev/null
}
MODE=software
# Compare modes: `touch ~/.box-software` before starting KDE to skip the GPU attempt, remove the file to allow it again.
if [ ! -e "$HOME/.box-software" ] && [ -f /nb/libboxgbm.so ] && [ -f /opt/mesa/lib/libgbm.so.1 ] && [ -e /dev/shm/box-render-node ] && start_kwin gpu; then
  MODE=gpu
  # Give it a few seconds to fall over (a failed GPU set-up shows up right after the socket appears).
  sleep 6
  kill -0 $KWIN 2>/dev/null || MODE=software
fi
if [ $MODE = software ]; then
  [ -s /tmp/kwin.log ] && cp /tmp/kwin.log /tmp/kwin-gpu.log   # what the GPU attempt said, if there was one
  kill $KWIN 2>/dev/null
  sleep 1
  if ! start_kwin software; then
    echo "KWin did not start. /tmp/kwin.log says:"
    tail -20 /tmp/kwin.log
    exit 1
  fi
fi
echo "KWin: $MODE rendering" | tee /tmp/kwin-mode

export WAYLAND_DISPLAY=wayland-1 XDG_MENU_PREFIX=plasma- XDG_CURRENT_DESKTOP=KDE XDG_SESSION_DESKTOP=KDE
export QT_QPA_PLATFORM=wayland QT_QUICK_BACKEND=software
# Services D-Bus starts on demand (kactivitymanagerd, kded, kioworker) inherit the environment of dbus-daemon,
# which was started before these were set; hand them over explicitly.
dbus-update-activation-environment WAYLAND_DISPLAY XDG_MENU_PREFIX XDG_CURRENT_DESKTOP XDG_SESSION_DESKTOP \
  QT_QPA_PLATFORM QT_QUICK_BACKEND XDG_RUNTIME_DIR HOME PATH LD_LIBRARY_PATH DBUS_SYSTEM_BUS_ADDRESS >/tmp/dbus-env.log 2>&1
# kded, kioworkers and the other services D-Bus starts need libboxfs too (it slows KDE's service-cache re-checks).
[ -n "$FS" ] && dbus-update-activation-environment LD_PRELOAD="$FS" >>/tmp/dbus-env.log 2>&1
# KDE's application cache was being rewritten about once a minute (each rewrite re-reads every .desktop file and
# reloads the menu), which keeps plasmashell busy. Start from a clean, complete cache, make sure the standard
# application directories exist,.
mkdir -p /root/.local/share/applications /usr/local/share/applications
rm -f "$HOME"/.cache/ksycoca6_* 2>/dev/null
kbuildsycoca6 --noincremental >/tmp/sycoca.log 2>&1
foot >/tmp/foot.log 2>&1 &   # first, so there is a terminal even while Plasma is still starting
# Under memory pressure, Qt sometimes fails to map a plugin ("failed to map to memory") while plasmashell,
# kactivitymanagerd and kded all start at once, and then Plasma comes up without its panel. Start the
# helpers one at a time first, and if plasmashell still logs the error, start it again.
for svc in org.kde.ActivityManager org.kde.kded6; do
  dbus-send --session --print-reply --dest=org.freedesktop.DBus /org/freedesktop/DBus \
    org.freedesktop.DBus.StartServiceByName string:$svc uint32:0 >>/tmp/dbus-env.log 2>&1
done
# A panel that came up empty ("Add Widgets..." and nothing else) makes the desktop lag, and Plasma saves that layout and
# reuses it at every start. A healthy default layout lists many applets (launcher, pager, tasks, tray, clock...).
APPLETSRC="$HOME/.config/plasma-org.kde.plasma.desktop-appletsrc"
layout_ok() { [ -f "$APPLETSRC" ] && [ "$(grep -c '^plugin=org.kde.plasma\.' "$APPLETSRC")" -ge 3 ]; }
if [ -f "$APPLETSRC" ] && ! layout_ok; then
  echo "saved layout has no applets; resetting it" >>/tmp/plasma-retry.log
  cp "$APPLETSRC" /tmp/appletsrc.bad
  rm -f "$APPLETSRC"
fi
try=1
while [ $try -le 4 ]; do
  LD_PRELOAD="$FS" plasmashell >/tmp/plasma.log 2>&1 &
  PL=$!
  t=0
  BAD=""
  while [ $t -lt 90 ] && kill -0 $PL 2>/dev/null; do
    grep -q -E 'failed to map|Invalid metadata for package structure|Aborting shell load' /tmp/plasma.log && break
    # By now a default layout has been created and saved; if it has no applets the panel is empty.
    if [ $t -ge 30 ] && ! layout_ok; then BAD=1; break; fi
    [ $t -ge 30 ] && layout_ok && break
    sleep 3; t=$((t + 3))
  done
  if [ -z "$BAD" ] && kill -0 $PL 2>/dev/null && ! grep -q -E 'failed to map|Invalid metadata for package structure|Aborting shell load' /tmp/plasma.log; then
    break
  fi
  [ -n "$BAD" ] && cp "$APPLETSRC" /tmp/appletsrc.bad 2>/dev/null
  echo "plasmashell try $try failed, starting it again" >>/tmp/plasma-retry.log
  cp /tmp/plasma.log /tmp/plasma.try$try.log
  kill $PL 2>/dev/null; sleep 2
  # A failed start can save a layout with no panel in it, and the next start would reuse it.
  rm -f "$HOME/.config/plasma-org.kde.plasma.desktop-appletsrc"
  try=$((try + 1))
done
wait $KWIN
rc=$?
echo "KWin ended with status $rc" | tee /tmp/kwin-exit
tail -n 40 /tmp/kwin.log | grep -v vkGetCalibratedTimestamps >> /tmp/kwin-exit
