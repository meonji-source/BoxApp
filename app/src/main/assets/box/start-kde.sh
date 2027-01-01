#!/bin/sh
# Written by Box; edits are overwritten at the next start.
# Starts KDE Plasma inside Box's own screen. KWin runs as a nested compositor, drawn in software, and
# Plasma runs inside KWin. Logs: /tmp/dbus.log /tmp/kwin.log /tmp/sycoca.log /tmp/plasma.log
RT="${XDG_RUNTIME_DIR:-/tmp}"
HOST="$WAYLAND_DISPLAY"
# The boot splash: the distro's own Plymouth, drawing into boxld's stand-in /dev/fb0 (BOX_FB; the app shows that picture), with the Xiaomi
# logo from /sys/firmware/acpi/bgrt where the app's own start-up screen had it. Only when Plymouth is installed and the stand-in exists.
# The distro's theme is used if it has one (a plymouthd.conf); Alpine has none, so bgrt (the firmware logo with a spinner under it).
rm -f /tmp/box-wayland/splash-done
if [ -e /dev/fb0 ] && command -v plymouthd >/dev/null 2>&1 && command -v plymouth >/dev/null 2>&1; then
  pkill -KILL plymouthd 2>/dev/null
  mkdir -p /run/plymouth /etc/plymouth /var/lib/plymouth
  if ! grep -qs '^Theme=' /etc/plymouth/plymouthd.conf /usr/share/plymouth/plymouthd.defaults 2>/dev/null; then
    T=spinner; [ -d /usr/share/plymouth/themes/bgrt ] && T=bgrt
    printf '[Daemon]\nTheme=%s\nShowDelay=0\nDeviceTimeout=2\n' "$T" > /etc/plymouth/plymouthd.conf
  fi
  # No udev, no virtual terminal here: Plymouth is told to go straight to the framebuffer. Everything about it runs in the background:
  # nothing in it may ever hold up the desktop (a daemon that does not fork, or a client waiting on one, would otherwise stop this script).
  # plymouth.graphical: without a real VT Plymouth would go to details mode and skip all renderers; this forces the default splash path.
  ( plymouthd --mode=boot --no-daemon --pid-file=/run/plymouth/pid --kernel-command-line="plymouth.ignore-udev plymouth.graphical splash" >/tmp/plymouthd.log 2>&1 &
    sleep 1
    timeout 10 plymouth show-splash >>/tmp/plymouthd.log 2>&1
    timeout 10 plymouth update --status="starting the session" >>/tmp/plymouthd.log 2>&1
    # When the desktop is up (KWin's socket and Plasma both there, and a moment for the first picture) the app is told, and dissolves to it.
    # Whatever happens, the splash is released after 150 s. (The first 8 s are skipped: the previous session's socket and Plasma are still being cleared away.)
    sleep 8; i=8
    while [ $i -lt 150 ]; do
      if [ -S "$RT/wayland-1" ] && { pidof plasmashell >/dev/null 2>&1 || pgrep -f plasmashell >/dev/null 2>&1; }; then sleep 3; break; fi
      sleep 1; i=$((i + 1))
    done
    timeout 10 plymouth quit --retain-splash >>/tmp/plymouthd.log 2>&1
    echo "splash released after ${i}s" >>/tmp/plymouthd.log
    : > /tmp/box-wayland/splash-done ) >/dev/null 2>&1 &
fi
# Starting KDE again inside the same Box leaves the previous session's programs alive. They hold its old D-Bus and Wayland sockets:
# Klipper kept answering on a dead bus (so the clipboard bridge talked to it and nothing arrived), and a second Plasma stacks up
# behind the new one. End them, the old bus included, before anything new starts. (pkill -f on the command line: names are cut to
# 15 letters, so by-name matching missed most of them.)
for n in startplasma-wayland plasma_session ksmserver ksplashqml plasmashell kwin_wayland kwin_wayland_wrapper kded6 kcminit kcminit_startup \
         kglobalacceld kactivitymanagerd klipper Xwayland Xwayland.real ksmserver.real foot; do
  pkill -KILL -f "/usr/bin/$n( |\$)" 2>/dev/null
done
pkill -KILL -f "box-dbus.conf" 2>/dev/null
pkill -KILL -f "/usr/local/bin/box-clipboard" 2>/dev/null; pkill -KILL -f "dbus-monitor --session" 2>/dev/null; pkill -KILL wl-copy wl-paste 2>/dev/null
sleep 1
rm -f "$RT/wayland-1" "$RT/wayland-1.lock" /tmp/box-bus
# Chromium: as an X11 client its graphics path ends in "GPU process isn't usable" here (ANGLE's GL/GLES need GLX, which Xwayland lacks;
# its Vulkan backend wants window-surface extensions the driver does not offer). As a Wayland client it starts, but the frames it hands
# over as GPU buffers come out garbled (vertical streaks): Box has no GPU device node for Chromium to allocate on
# ("drmGetDeviceFromDevId() ... No such file or directory"). Tested on the device: Wayland with ANGLE on GLES and software compositing
# (--disable-gpu-compositing: the page goes over wl_shm) gives a clean page. The sandbox needs kernel features an app does not have.
# With the stand-in render node (the default; see below) Chromium gets a GPU the usual way and its GPU compositing stays on (chrome://gpu:
# Compositing: Hardware accelerated); the flag is only added when there is no node (~/.box-no-drm). The conf line tests at each Chromium start.
# The flags go in Alpine's own config file, which the chromium launcher reads, so plain "chromium" works. The line is rewritten at
# every start and by an apk commit hook, so a Chromium installed while the desktop is
# running is covered at once (the hook is Alpine's own mechanism: apk runs /etc/apk/commit_hooks.d/*).
mkdir -p /etc/apk/commit_hooks.d
cat > /etc/apk/commit_hooks.d/box-chromium <<'HOOK'
#!/bin/sh
# Box: Chromium's flags for this device (GPU path, X11 backend, no sandbox); see start-kde.sh
[ "$1" = post-commit ] || exit 0
[ -f /etc/chromium/chromium.conf ] || exit 0
sed -i '/# box-flags$/d' /etc/chromium/chromium.conf
printf '%s\n' 'CHROMIUM_FLAGS="$CHROMIUM_FLAGS --no-sandbox --ozone-platform=wayland --use-gl=angle --use-angle=gles"; [ -e /dev/dri/renderD128 ] || CHROMIUM_FLAGS="$CHROMIUM_FLAGS --disable-gpu-compositing" # box-flags' >> /etc/chromium/chromium.conf
exit 0
HOOK
chmod 755 /etc/apk/commit_hooks.d/box-chromium
/etc/apk/commit_hooks.d/box-chromium post-commit
# Debian/Ubuntu: the chromium package (not the snap stub) sources /etc/chromium.d/* at start, so the same flags go there
# (a file of ours, so it survives package upgrades and needs no hook).
if [ -d /etc/chromium.d ] || [ -f /etc/debian_version ]; then
  mkdir -p /etc/chromium.d
  printf '%s\n' 'export CHROMIUM_FLAGS="$CHROMIUM_FLAGS --no-sandbox --ozone-platform=wayland --use-gl=angle --use-angle=gles"; [ -e /dev/dri/renderD128 ] || export CHROMIUM_FLAGS="$CHROMIUM_FLAGS --disable-gpu-compositing"' > /etc/chromium.d/box-flags
fi

# KWin gives its privileged Wayland interfaces (the task manager's window list, the lock screen overlay, key state, fake input) only to
# programs whose executable is on a list, and here every program's executable is the loader (libboxld.so), so none of them match:
# the taskbar showed no running apps. This turns that check off; the nested KWin only ever talks to this session's own programs.
export KWIN_WAYLAND_NO_PERMISSION_CHECKS=1
mkdir -p /tmp/box-wayland; export XAUTHORITY=/tmp/box-wayland/Xauthority     # the Xwayland stand-in below keeps this pointing at the current cookie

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
# What D-Bus starts (kded6, the activity manager, ...) gets the bus's own environment, and the bus here refuses to pass one on
# afterwards ("unknown uid"). kded6 without these built the application cache from the wrong menu (applications.menu instead of
# plasma-applications.menu) while plasmashell built it from the right one, and the two replaced each other's cache about twice a second,
# which is what emptied the application launcher.
export XDG_MENU_PREFIX=plasma- XDG_CURRENT_DESKTOP=KDE XDG_SESSION_DESKTOP=KDE
# The same goes for the window that the Log Out / Shut Down / Restart buttons open first (ksmserver-logout-greeter, started by D-Bus
# on demand): without WAYLAND_DISPLAY it cannot reach KWin (socket wayland-1, see below), has no window to show and the button does
# nothing. It is a small dialog, so it draws in software: no dependence on the GPU stand-in, which D-Bus cannot pass on either.
WAYLAND_DISPLAY=wayland-1 QT_QPA_PLATFORM=wayland XDG_SESSION_TYPE=wayland QT_QUICK_BACKEND=software \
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
# KWin asks for a cursor theme called "default", which Alpine does not ship ("Failed to load cursor theme"), so it drew a stand-in
# arrow whose size changed with the shape. Point "default" and the environment at the Breeze cursors that are installed.
if [ -d /usr/share/icons/breeze_cursors ]; then
  mkdir -p /usr/share/icons/default
  [ -f /usr/share/icons/default/index.theme ] || printf '[Icon Theme]\nName=Default\nInherits=breeze_cursors\n' > /usr/share/icons/default/index.theme
  export XCURSOR_THEME=breeze_cursors XCURSOR_SIZE=24
  dbus-update-activation-environment XCURSOR_THEME=breeze_cursors XCURSOR_SIZE=24 >/dev/null 2>&1 || true
fi
# Plasma's "Shake Cursor" effect enlarges the pointer while it is moved around quickly and shrinks it when it stops. Not wanted here.
if command -v kwriteconfig6 >/dev/null 2>&1; then
  kwriteconfig6 --file kwinrc --group Plugins --key shakecursorEnabled false
  # Box runs one session for one account. "Switch User" needs a login manager with seats and several sessions, which is not here, so
  # its entry is taken out of the menus instead of being a button that does nothing.
  kwriteconfig6 --file kdeglobals --group "KDE Action Restrictions" --key "action/switch_user" false
elif [ ! -f "$HOME/.config/kwinrc" ]; then
  mkdir -p "$HOME/.config"; printf '[Plugins]\nshakecursorEnabled=false\n' > "$HOME/.config/kwinrc"
fi
FS=""
[ -f /nb/libboxfs.so ] && [ ! -e "$HOME/.box-nocache" ] && FS=/nb/libboxfs.so
# Box's stand-in GPU (libboxgbm) for every program of the session, not only KWin and Firefox: a render node for programs that look
# for one (Chromium, ...), and frames allocated by Box so they can be shown. Everything started from here inherits it.
GP=""
[ -f /nb/libboxgbm.so ] && { [ -e /usr/lib/libwayland-client.so.0 ] || [ -e /usr/lib/aarch64-linux-gnu/libwayland-client.so.0 ]; } && [ ! -e "$HOME/.box-no-gpu-apps" ] && GP=/nb/libboxgbm.so
PRE="$GP${FS:+ $FS}"
# X11 programs: KWin starts a rootless Xwayland when asked (it takes display :0 here) and Plasma hands DISPLAY to what it starts.
XW=""
if [ -x /usr/bin/Xwayland ]; then
  XW="--xwayland"
  pkill -KILL Xwayland.real 2>/dev/null
  rm -f /tmp/.X*-lock /tmp/.X11-unix/X* 2>/dev/null
  mkdir -p /tmp/.X11-unix; chmod 1777 /tmp/.X11-unix 2>/dev/null
fi
# KWin starts Xwayland with its own environment, whose LD_LIBRARY_PATH points at Box's Mesa; Xwayland's libGL then fails to
# relocate ("loader_dri3_...: symbol not found") and it dies. The real program is moved aside and a stand-in starts it without those.
if [ -x /usr/bin/Xwayland ] && ! grep -q BOX_XWL /usr/bin/Xwayland 2>/dev/null; then
  mv /usr/bin/Xwayland /usr/bin/Xwayland.real
fi
if [ -x /usr/bin/Xwayland.real ]; then
  cat >/usr/bin/Xwayland <<'XWL'
#!/bin/sh
# BOX_XWL
unset LD_LIBRARY_PATH MESA_LOADER_DRIVER_OVERRIDE GALLIUM_DRIVER VK_ICD_FILENAMES MESA_EXTENSION_OVERRIDE
# KWin gives Xwayland a cookie file with a new random name each session (-auth <file>); X programs need it ("Authorization required").
# A fixed name points at the current one, and XAUTHORITY is set to that name for the whole session (start-kde).
p=; for a in "$@"; do [ "$p" = -auth ] && ln -sf "$a" /tmp/box-wayland/Xauthority; p=$a; done
exec /usr/bin/Xwayland.real "$@"
XWL
  chmod 755 /usr/bin/Xwayland
fi
# Xwayland draws with the CPU: its GPU path (glamor) needs a GBM device and crashed it over and over ("crashed 4 times").
export XWAYLAND_NO_GLAMOR=1
# With boxld's stand-in render node (BOX_DRM; Guest.kt, off with ~/.box-no-drm) libboxgbm's fake GPU is that node instead of /dev/null, so KWin
# advertises 226:128, a device number programs can look up (Chromium asked about /dev/null's 1:3 and found no GPU). The node has to be a whole
# stand-in for this to be safe: a stat through its descriptor says 0:0 so Zink does not try to match it to a GPU it cannot match (that failure,
# "ZINK: failed to choose pdev" then "failed to create dri2 screen", left plasmashell with no wallpaper and no panel).
[ -e /dev/dri/renderD128 ] && export BOX_RENDER_NODE=/dev/dri/renderD128
start_kwin() {
  rm -f "$RT/wayland-1" "$RT/wayland-1.lock"
  if [ "$1" = gpu ]; then
    LD_PRELOAD="/nb/libboxgbm.so $FS" LD_LIBRARY_PATH=/opt/mesa/lib VK_ICD_FILENAMES=/opt/turnip/icd.json \
    MESA_LOADER_DRIVER_OVERRIDE=zink GALLIUM_DRIVER=zink KWIN_COMPOSE=O2 \
    MESA_EXTENSION_OVERRIDE="-GL_ARB_timer_query -GL_EXT_timer_query -GL_EXT_disjoint_timer_query" \
      kwin_wayland $XW --wayland-display "$HOST" --socket wayland-1 >/tmp/kwin.log 2>&1 &
  else
    LD_PRELOAD="/nb/libboxgbm.so $FS" KWIN_COMPOSE=Q kwin_wayland $XW --wayland-display "$HOST" --socket wayland-1 >/tmp/kwin.log 2>&1 &
  fi
  KWIN=$!
  i=0
  while [ ! -S "$RT/wayland-1" ] && [ $i -lt 60 ] && kill -0 $KWIN 2>/dev/null; do sleep 1; i=$((i + 1)); done
  [ -S "$RT/wayland-1" ] && kill -0 $KWIN 2>/dev/null
}
# ---- Full session (experimental): `touch ~/.box-full-session`, then start KDE. ----
# Plasma's own startup (startplasma-wayland) starts KWin, the session manager (ksmserver: Logout, Restart, Shutdown), the splash screen
# and the other session parts, instead of this script starting KWin and plasmashell by hand. Everything shares one environment, so
# the settings KWin and the programs need are all set here. It can take a few minutes. Only if Plasma's startup ends by itself is the usual start below used. Logs: /tmp/startplasma.log (and /tmp/kwin.log).
# Ends the session's programs by their command line. (pkill takes ONE pattern, and process names are cut to 15 letters, so
# `pkill startplasma-wayland ...` matched nothing and earlier attempts stayed alive behind the new one.)
killp() {
  sig=$1; shift
  for n in "$@"; do pkill -"$sig" -f "/usr/bin/$n( |\$)" 2>/dev/null; done
}
SESSION_PROGS="startplasma-wayland plasma_session ksmserver ksmserver.real ksplashqml plasmashell kwin_wayland kwin_wayland_wrapper kded6 kcminit kcminit_startup Xwayland Xwayland.real"
full_session() {
  killp KILL $SESSION_PROGS; sleep 1
  rm -f /tmp/.X*-lock /tmp/.X11-unix/X* "$RT/wayland-1" "$RT/wayland-1.lock"
  . /etc/box/env.sh 2>/dev/null
  export LD_PRELOAD="$PRE" KWIN_COMPOSE=O2 XDG_SESSION_TYPE=wayland
  if [ -f /opt/mesa/lib/libEGL.so.1 ] && [ -f /opt/turnip/icd.json ] && [ ! -e "$HOME/.box-software" ]; then
    export GALLIUM_DRIVER=zink MESA_EXTENSION_OVERRIDE="-GL_ARB_timer_query -GL_EXT_timer_query -GL_EXT_disjoint_timer_query"
  else
    export KWIN_COMPOSE=Q
  fi
  # Plasma's own session locks the screen after a few minutes idle; on a tablet that only gets in the way (Android has its own lock).
  if command -v kwriteconfig6 >/dev/null 2>&1; then
    kwriteconfig6 --file kscreenlockerrc --group Daemon --key Autolock false
    kwriteconfig6 --file kscreenlockerrc --group Daemon --key LockOnResume false
    # (An earlier build turned the splash screen off; those two settings are removed again so the default splash comes back.)
    kwriteconfig6 --file ksplashrc --group KSplash --key Engine --delete
    kwriteconfig6 --file ksplashrc --group KSplash --key Theme --delete
  fi
  export WAYLAND_DISPLAY="$HOST"          # the host compositor: KWin runs nested inside it
  [ -n "$XW" ] && export DISPLAY=:0
  dbus-update-activation-environment ${DISPLAY:+DISPLAY} XDG_SESSION_TYPE >/dev/null 2>&1
  # Diagnostics: why does the session shut itself down? Plasma's startup log rules plus a once-a-second list of its processes.
  export QT_LOGGING_RULES="org.kde.startup.debug=true;org.kde.plasma.session.debug=true;kde.ksmserver.debug=true"
  # kcminit (applies the font and style settings first thing) hangs here and plasma_session waits for it forever, so plasmashell
  # never starts. The settings are read by the programs themselves anyway: the early step is skipped.
  # ksmserver runs `kcminit` itself as well (06:25:22 in full-ps.log, and plasmashell never followed), so both are skipped.
  for kp in kcminit_startup kcminit; do
    if [ -x /usr/bin/$kp ] && ! grep -q BOX_SKIP /usr/bin/$kp 2>/dev/null; then
      [ -e /usr/bin/$kp.real ] || mv /usr/bin/$kp /usr/bin/$kp.real
      printf '#!/bin/sh\n# BOX_SKIP\nexit 0\n' > /usr/bin/$kp; chmod 755 /usr/bin/$kp
    fi
  done
  pkill -KILL kcminit 2>/dev/null
  # ksmserver is an X11 program here (it talks to Xwayland) and Qt opens an OpenGL context as it starts. That goes through Box's Mesa
  # (LD_LIBRARY_PATH), which has no X11 support: eglInitialize reads the X display as a Wayland one and the program dies with a
  # segmentation fault before it registers anything, so Logout, Restart and Shutdown had nothing to talk to. ksmserver draws nothing,
  # so it starts without OpenGL (a stand-in starts the real program, like Xwayland above).
  if [ -x /usr/bin/ksmserver ] && ! grep -q BOX_KSM /usr/bin/ksmserver 2>/dev/null; then
    [ -e /usr/bin/ksmserver.real ] || mv /usr/bin/ksmserver /usr/bin/ksmserver.real
  fi
  if [ -x /usr/bin/ksmserver.real ]; then
    cat >/usr/bin/ksmserver <<'KSM'
#!/bin/sh
# BOX_KSM
export QT_XCB_GL_INTEGRATION=none
exec /usr/bin/ksmserver.real "$@"
KSM
    chmod 755 /usr/bin/ksmserver
  fi
  # plasma_session starts kded6 and waits for it to take its D-Bus name org.kde.kded6; here that never happened (log: Starting "kded6",
  # no "finished"). Started first, like the usual start does, the name is taken and plasma_session goes on.
  LD_PRELOAD="$PRE" kded6 >/tmp/kded6.log 2>&1 &
  j=0
  while [ $j -lt 30 ] && ! dbus-send --session --print-reply=literal --dest=org.freedesktop.DBus / org.freedesktop.DBus.GetNameOwner string:org.kde.kded6 >/dev/null 2>&1; do sleep 1; j=$((j + 1)); done
  echo "Full session: kded6 owns its D-Bus name after ${j}s ($([ $j -lt 30 ] && echo yes || echo NO))"
  startplasma-wayland >/tmp/startplasma.log 2>&1 &
  SP=$!
  ( while kill -0 $SP 2>/dev/null; do
      echo "== $(date +%T)"; ps -eo pid,ppid,etime,args 2>/dev/null | grep -E "startplasma|plasma_session|ksmserver|ksplash|kwin_wayland|plasmashell|kded6|Xwayland|kcminit|kdeinit" | grep -v grep
      sleep 1
    done; echo "== $(date +%T) startplasma-wayland exited" ) >/tmp/full-ps.log 2>&1 &
  # No time limit: it can take minutes, and stopping it half-way left the session running behind the usual start (two desktops on
  # top of each other). Only if startplasma-wayland itself ends does this return failure.
  # KWin that dies is started again by its wrapper about once a second, so "kwin_wayland is running" proves nothing. A changing
  # process id is a restart; after 5 of them before Plasma is up, the full session is given up and the usual start takes over.
  i=0; seen=""; restarts=0
  while kill -0 $SP 2>/dev/null; do
    kw=$(pidof kwin_wayland 2>/dev/null)
    if [ -n "$kw" ] && [ "$kw" != "$seen" ]; then [ -n "$seen" ] && restarts=$((restarts + 1)); seen=$kw; fi
    pidof plasmashell >/dev/null 2>&1 && [ -n "$kw" ] && return 0
    if [ $restarts -ge 5 ]; then
      echo "Full session: KWin crashed and was restarted $restarts times without Plasma coming up; giving up on it."
      return 1
    fi
    # plasma_session does not always get to its autostart phases here (the log stops at: Starting "ksmserver"); plasmashell is the one
    # part that has to be up, so after 45 s it is started directly, like the usual start does. If plasma_session starts one later,
    # the second copy exits by itself (one per session).
    if [ -z "$PSH" ] && [ $i -ge 45 ] && ! pidof plasmashell >/dev/null 2>&1 && [ -S "$RT/wayland-1" ]; then
      PSH=1; echo "Full session: plasma_session did not start plasmashell in 45s; starting it directly."
      WAYLAND_DISPLAY=wayland-1 LD_PRELOAD="$PRE" MOZ_DRM_DEVICE=/dev/null plasmashell >/tmp/plasma.log 2>&1 &
    fi
    # A terminal inside KWin while Plasma is still starting, so there is something to type into (and a way to look around).
    if [ -z "$FOOT" ] && [ -S "$RT/wayland-1" ] && [ $i -ge 5 ]; then
      FOOT=1; WAYLAND_DISPLAY=wayland-1 LD_PRELOAD="$PRE" foot >/tmp/foot.log 2>&1 &
    fi
    sleep 1; i=$((i + 1))
    if [ $((i % 30)) -eq 0 ]; then
      echo "Full session: running now: $(ps -eo comm 2>/dev/null | grep -E 'plasma|ksm|ksplash|kwin|kded|kcm|kdeinit|kactivity|Xwayland|polkit|baloo|kglobal|org_kde|xdg-desktop' | sort | uniq -c | tr -s ' ' | tr '\n' ';')"
      echo "Full session: startup log: $(grep -E 'org\.kde\.(startup|plasma\.session)|ksmserver|plasmashell' /tmp/startplasma.log 2>/dev/null | tail -5 | cut -c1-110 | tr '\n' '|')"
      echo "Full session: D-Bus names: $(dbus-send --session --print-reply=literal --dest=org.freedesktop.DBus /org/freedesktop/DBus org.freedesktop.DBus.ListNames 2>&1 | tr ' ' '\n' | grep -v '^:' | grep -E 'org\.(kde|freedesktop\.(Notifications|ScreenSaver))' | tr '\n' ' ' | cut -c1-300)"
    fi
    [ $((i % 20)) -eq 0 ] && echo "Full session: still starting (${i}s): plasmashell $(pidof plasmashell >/dev/null 2>&1 && echo up || echo missing), kwin_wayland $([ -n "$kw" ] && echo up || echo missing), KWin restarts so far: $restarts"
  done
  return 1
}
if [ -e "$HOME/.box-full-session" ] && command -v startplasma-wayland >/dev/null 2>&1; then
  if full_session; then
    echo "Full session: running" | tee /tmp/kwin-mode
    [ -z "$FOOT" ] && { WAYLAND_DISPLAY=wayland-1 LD_PRELOAD="$PRE" foot >/tmp/foot.log 2>&1 & }
    [ -x /usr/local/bin/box-clipboard ] && { /usr/local/bin/box-clipboard >/tmp/clipboard.log 2>&1 & }
    wait $SP
    echo "Full session ended with status $?" | tee /tmp/kwin-exit
    exit 0
  fi
  echo "Full session did not come up; /tmp/startplasma.log says:"
  tail -30 /tmp/startplasma.log
  kill $SP 2>/dev/null; killp TERM $SESSION_PROGS; sleep 2
  killp KILL $SESSION_PROGS   # includes Xwayland: the display number :0 must be free again for the usual start
  rm -f /tmp/.X*-lock /tmp/.X11-unix/X* "$RT/wayland-1" "$RT/wayland-1.lock" 2>/dev/null
  unset LD_PRELOAD KWIN_COMPOSE GALLIUM_DRIVER MESA_EXTENSION_OVERRIDE
  export WAYLAND_DISPLAY="$HOST"
  echo "Continuing with the usual start."
fi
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
    grep -v vkGetCalibrated /tmp/kwin.log | tail -40
    echo "boxld trace (failed calls, execs):"
    tail -25 /tmp/boxld-trace.txt 2>/dev/null
    exit 1
  fi
fi
echo "KWin: $MODE rendering" | tee /tmp/kwin-mode

# Apps get the GPU too, not only KWin: the same settings a login shell has (Zink and Turnip, see /etc/box/env.sh).
# Loaded after KWin has started, so KWin keeps its own set-up. `touch ~/.box-no-gpu-apps` leaves apps in software.
# Qt Quick (Plasma and many KDE apps) draws on the GPU too; `touch ~/.box-qt-software` puts only that back in software.
QUICK=software
if [ ! -e "$HOME/.box-no-gpu-apps" ] && [ -f /etc/box/env.sh ]; then
  . /etc/box/env.sh
  if [ -f /opt/mesa/lib/libEGL.so.1 ] && [ -f /opt/turnip/icd.json ]; then
    export MESA_EXTENSION_OVERRIDE="-GL_ARB_timer_query -GL_EXT_timer_query -GL_EXT_disjoint_timer_query"   # as for KWin
    [ ! -e "$HOME/.box-qt-software" ] && QUICK=gpu
  fi
fi
[ -n "$XW" ] && export DISPLAY=:0
export WAYLAND_DISPLAY=wayland-1 XDG_MENU_PREFIX=plasma- XDG_CURRENT_DESKTOP=KDE XDG_SESSION_DESKTOP=KDE
export QT_QPA_PLATFORM=wayland
if [ $QUICK = software ]; then export QT_QUICK_BACKEND=software; else unset QT_QUICK_BACKEND; fi
# Services D-Bus starts on demand (kactivitymanagerd, kded, kioworker) inherit the environment of dbus-daemon,
# which was started before these were set; hand them over explicitly.
dbus-update-activation-environment ${DISPLAY:+DISPLAY} WAYLAND_DISPLAY XDG_MENU_PREFIX XDG_CURRENT_DESKTOP XDG_SESSION_DESKTOP \
  QT_QPA_PLATFORM XDG_RUNTIME_DIR HOME PATH LD_LIBRARY_PATH DBUS_SYSTEM_BUS_ADDRESS >/tmp/dbus-env.log 2>&1
# The GPU settings, for apps D-Bus starts. Only the ones that are set.
for v in QT_QUICK_BACKEND MESA_EXTENSION_OVERRIDE XDG_SESSION_TYPE MOZ_ENABLE_WAYLAND VK_ICD_FILENAMES LIBGL_DRIVERS_PATH LIBGL_KOPPER_DRI2 MESA_LOADER_DRIVER_OVERRIDE MESA_VK_WSI_DEBUG; do
  eval "[ -n \"\${$v:-}\" ]" && dbus-update-activation-environment "$v" >>/tmp/dbus-env.log 2>&1
done
# kded, kioworkers and the other services D-Bus starts need libboxfs too (it slows KDE's service-cache re-checks).
[ -n "$PRE" ] && dbus-update-activation-environment LD_PRELOAD="$PRE" >>/tmp/dbus-env.log 2>&1
dbus-update-activation-environment BOX_GPU_STANDIN="${GP:+1}" MOZ_DRM_DEVICE=/dev/null >>/tmp/dbus-env.log 2>&1
# KDE's application cache was being rewritten about once a minute (each rewrite re-reads every .desktop file and
# reloads the menu), which keeps plasmashell busy. Start from a clean, complete cache, make sure the standard
# application directories exist,.
mkdir -p /root/.local/share/applications /usr/local/share/applications
rm -f "$HOME"/.cache/ksycoca6_* 2>/dev/null
# KSvg keeps its element cache in one config FILE named ksvg-elements; a directory of that name makes every lookup fail
# ("inaccessible config location") and slows the whole desktop.
[ -d "$HOME/.cache/ksvg-elements" ] && rm -rf "$HOME/.cache/ksvg-elements" 2>/dev/null
# The launcher starts /usr/lib/firefox/firefox by full path, so /usr/local/bin/firefox (which loads Box's stand-in GPU device) would
# be skipped. Point the menu entry at the wrapper; the cache below is rebuilt right after.
if [ -f /usr/share/applications/firefox.desktop ] && grep -q "^Exec=/usr/lib/firefox/firefox" /usr/share/applications/firefox.desktop; then
  sed -i 's|^Exec=/usr/lib/firefox/firefox|Exec=/usr/local/bin/firefox|' /usr/share/applications/firefox.desktop
fi
# KDE starts /usr/bin/kbuildsycoca6 by its full path, so the real program is moved aside (.real) and a stand-in takes its place.
if [ -x /usr/bin/kbuildsycoca6 ] && ! grep -q BOX_REBUILD /usr/bin/kbuildsycoca6 2>/dev/null; then
  mv /usr/bin/kbuildsycoca6 /usr/bin/kbuildsycoca6.real
fi
rm -f /usr/local/bin/kbuildsycoca6
/usr/bin/kbuildsycoca6.real --noincremental >/tmp/sycoca.log 2>&1
# After this build the cache is complete. Something keeps rewriting it (the whole file, several times a minute), which empties
# the application launcher for a moment each time. The stand-in records who asked (/tmp/sycoca-calls.log) and does nothing.
# To rebuild by hand: BOX_REBUILD=1 kbuildsycoca6 --noincremental
rm -f /tmp/sycoca-calls.log
cat >/usr/bin/kbuildsycoca6 <<'WRAP'
#!/bin/sh
if [ -n "$BOX_REBUILD" ]; then exec /usr/bin/kbuildsycoca6.real "$@"; fi
echo "$(date +%T) skipped kbuildsycoca6 $* (parent $PPID: $(tr '\0' ' ' </proc/$PPID/cmdline 2>/dev/null))" >>/tmp/sycoca-calls.log
exit 0
WRAP
chmod 755 /usr/bin/kbuildsycoca6
LD_PRELOAD="$PRE" foot >/tmp/foot.log 2>&1 &   # first, so there is a terminal even while Plasma is still starting
# Under memory pressure, Qt sometimes fails to map a plugin ("failed to map to memory") while plasmashell,
# kactivitymanagerd and kded all start at once, and then Plasma comes up without its panel. Start the
# helpers one at a time first, and if plasmashell still logs the error, start it again.
# kded6 is started here, with the full environment (and libboxfs), instead of by D-Bus.
LD_PRELOAD="$PRE" kded6 >/tmp/kded6.log 2>&1 &
sleep 1
for svc in org.kde.ActivityManager org.kde.kded6; do
  dbus-send --session --print-reply --dest=org.freedesktop.DBus /org/freedesktop/DBus \
    org.freedesktop.DBus.StartServiceByName string:$svc uint32:0 >>/tmp/dbus-env.log 2>&1
done
try=1
while [ $try -le 4 ]; do
  # Two failed starts on the GPU: try Plasma in software instead.
  if [ $try -eq 3 ] && [ $QUICK = gpu ]; then
    QUICK=software
    export QT_QUICK_BACKEND=software
    dbus-update-activation-environment QT_QUICK_BACKEND >>/tmp/dbus-env.log 2>&1
  fi
  LD_PRELOAD="$PRE" MOZ_DRM_DEVICE=/dev/null plasmashell >/tmp/plasma.log 2>&1 &
  PL=$!
  t=0
  while [ $t -lt 90 ] && kill -0 $PL 2>/dev/null; do
    grep -q -E 'failed to map|Invalid metadata for package structure|Aborting shell load' /tmp/plasma.log && break
    sleep 3; t=$((t + 3))
  done
  if kill -0 $PL 2>/dev/null && ! grep -q -E 'failed to map|Invalid metadata for package structure|Aborting shell load' /tmp/plasma.log; then
    break
  fi
  echo "plasmashell try $try failed, starting it again" >>/tmp/plasma-retry.log
  cp /tmp/plasma.log /tmp/plasma.try$try.log
  kill $PL 2>/dev/null; sleep 2
  # A failed start can save a layout with no panel in it, and the next start would reuse it.
  # Keep a copy of the layout as it was before the first retry.
  [ $try -eq 1 ] && cp "$HOME/.config/plasma-org.kde.plasma.desktop-appletsrc" "$HOME/.config/box-appletsrc.bak" 2>/dev/null
  rm -f "$HOME/.config/plasma-org.kde.plasma.desktop-appletsrc"
  try=$((try + 1))
done
# Android's clipboard and KDE's stay the same (see assets/box/clipboard.sh).
[ -x /usr/local/bin/box-clipboard ] && { /usr/local/bin/box-clipboard >/tmp/clipboard.log 2>&1 & }
echo "Qt Quick: $QUICK rendering" >>/tmp/kwin-mode
wait $KWIN
rc=$?
echo "KWin ended with status $rc" | tee /tmp/kwin-exit
tail -n 40 /tmp/kwin.log | grep -v vkGetCalibratedTimestamps >> /tmp/kwin-exit
