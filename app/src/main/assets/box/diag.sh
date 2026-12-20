#!/bin/sh
# box-diag: one-shot health and performance report of the running desktop. Started by the "Run diagnostics" button
# in the desktop screen (Box > WaylandActivity) or by hand ("box-diag"). Writes /root/box-diag.txt and prints
# "##PROGRESS n/N text" lines so the button can show progress. It only reads, except the last step's clipboard test, which sets the
# desktop clipboard to a test text for a moment and puts the previous text back.
#
# During the stall test (30 s) the button turns into "Tap when it stalls": every tap is a timestamp that is matched
# against the stalls this script measures on its own, so what you FELT and what was MEASURED can be compared.

R=/root/box-diag.txt
TOTAL=10
WIN=30          # seconds of the stall / CPU test
MARKS=/tmp/box-diag-marks
: > "$R"

step() { echo "##PROGRESS $1/$TOTAL $2"; printf '\n==================== [%s/%s] %s\n' "$1" "$TOTAL" "$2" >> "$R"; }
out() { cat >> "$R"; }
say() { printf '%s\n' "$*" >> "$R"; }
pidof1() { pgrep -x "$1" 2>/dev/null | head -1; }

# Every thread: "tid|name|cpu ticks|core it last ran on|pid"
snap() {
  awk '{
    s=$0; i=index(s,"("); j=0
    for (k=length(s); k>0; k--) if (substr(s,k,1)==")") { j=k; break }
    comm=substr(s,i+1,j-i-1); rest=substr(s,j+2); n=split(rest,a," ")
    split(FILENAME,p,"/"); pid=p[3]; tid=(p[4]=="task") ? p[5] : pid
    print tid "|" comm "|" a[12]+a[13] "|" a[37] "|" pid
  }' /proc/[0-9]*/task/[0-9]*/stat 2>/dev/null > "$1"
}
# Busiest threads between two snapshots, as % of one core over $3 seconds
busiest() {
  awk -F'|' -v dur="$3" 'NR==FNR { b[$1]=$3; next }
    ($1 in b) { d=$3-b[$1]; if (d >= 3) printf "%6.1f%%  %-24s tid=%s pid=%s last core=%s\n", d/dur, $2, $1, $5, $4 }' "$1" "$2" | sort -rn | head -${4:-20}
}
# Busiest processes (threads added up)
busiest_proc() {
  awk -F'|' -v dur="$3" 'NR==FNR { b[$1]=$3; next }
    ($1 in b) { d=$3-b[$1]; c[$5]+=d; if ($1==$5) nm[$5]=$2 }
    END { for (p in c) if (c[p] >= 3) printf "%6.1f%%  %s (pid %s)\n", c[p]/dur, nm[p], p }' "$1" "$2" | sort -rn | head -12
}

step 1 "System"
{
  echo "report time: $(date)"
  echo "uptime: $(cut -d' ' -f1 /proc/uptime) s"
  echo "kernel: $(uname -r)"
  echo "cpu cores: $(grep -c '^processor' /proc/cpuinfo)"
  echo "kwin mode: $(cat /tmp/kwin-mode 2>/dev/null)   ~/.box-software: $([ -e $HOME/.box-software ] && echo present || echo absent)   ~/.box-nocache: $([ -e $HOME/.box-nocache ] && echo present || echo absent)"
  echo "libs: $(ls /nb 2>/dev/null | tr '\n' ' ')"
  echo "-- memory"
  free -m 2>&1
  grep -E 'MemAvailable|SwapTotal|SwapFree' /proc/meminfo
  echo "-- processes"
  ps -o pid,time,args 2>/dev/null | grep -v -E 'ps -o|grep|sort|awk' | head -60
} | out

step 2 "Desktop pieces"
{
  KW=$(pidof1 kwin_wayland); PL=$(pidof1 plasmashell)
  echo "kwin_wayland pid=${KW:-none}  plasmashell pid=${PL:-none}  kded6 pid=$(pidof1 kded6)  boxlogin1 pid=$(pidof1 libboxlogin1.so)"
  for p in $KW $PL; do
    echo "pid $p ($(cat /proc/$p/comm 2>/dev/null)): libboxfs mapped=$(grep -c libboxfs /proc/$p/maps 2>/dev/null)  libboxgbm mapped=$(grep -c libboxgbm /proc/$p/maps 2>/dev/null)  fds=$(ls /proc/$p/fd 2>/dev/null | wc -l)  inotify fds=$(grep -l inotify /proc/$p/fdinfo/* 2>/dev/null | wc -l)  $(grep -E 'VmRSS|Threads' /proc/$p/status 2>/dev/null | tr '\n' ' ')"
  done
  echo "-- programs with the Adreno driver (Turnip) loaded; an app missing here draws on the CPU"
  for m in /proc/[0-9]*/maps; do
    grep -q libvulkan_freedreno "$m" 2>/dev/null && { d=${m%/maps}; echo "  $(cat $d/comm 2>/dev/null) (pid ${d#/proc/})"; }
  done
  echo "-- boxgbm fallbacks: frames of programs that fell back to driver allocation are never shown by Box"
  FB=$(cat /tmp/boxgbm-fallbacks 2>/dev/null)
  if [ -n "$FB" ] && [ "$FB" != 0 ]; then echo "  $FB buffers fell back (the app draws with its own allocation and stays invisible or stale)"; fi
  echo "-- login1 (session backend)"
  DBUS_SYSTEM_BUS_ADDRESS=unix:path=/tmp/box-bus dbus-send --system --print-reply --dest=org.freedesktop.login1 /org/freedesktop/login1 org.freedesktop.login1.Manager.CanPowerOff 2>&1 | tail -2
  echo "login1.log: $(tail -3 /tmp/login1.log 2>/dev/null | tr '\n' ' ')"
  echo "-- Plasma layout (a healthy default lists many applets; an empty panel lists none)"
  A=$HOME/.config/plasma-org.kde.plasma.desktop-appletsrc
  if [ -f "$A" ]; then
    echo "applets: $(grep -c '^plugin=org.kde.plasma\.' "$A")   containments: $(grep -c '^plugin=org.kde.\(panel\|desktopcontainment\)' "$A")"
    grep '^plugin=' "$A" | sort | uniq -c
  else
    echo "no appletsrc file"
  fi
  echo "plasma-retry.log: $(cat /tmp/plasma-retry.log 2>/dev/null | tr '\n' ' ')"
  echo "-- service cache (KSycoca) files; a time that keeps changing means it keeps being rebuilt"
  ls -l --time-style=full-iso $HOME/.cache/ksycoca6_* 2>&1 | head -12
} | out

step 3 "Logs"
{
  echo "-- kwin-exit"; cat /tmp/kwin-exit 2>/dev/null | head -20
  echo "-- plasma.log: $(cat /tmp/plasma.log 2>/dev/null | wc -l) lines, last 25"; tail -25 /tmp/plasma.log 2>/dev/null
  echo "-- kwin.log: last 25 (calibrated-timestamp noise hidden)"; grep -v vkGetCalibratedTimestamps /tmp/kwin.log 2>/dev/null | tail -25
  echo "-- sycoca.log"; tail -5 /tmp/sycoca.log 2>/dev/null
  echo "-- dbus-env.log"; tail -5 /tmp/dbus-env.log 2>/dev/null
  echo "-- Box compositor log"
  for f in /tmp/box-wl.log /tmp/box-wayland/box-wl.log; do
    [ -f "$f" ] || continue
    echo "$f: $(grep -c -i stall $f) stall lines, $(grep -c -i panic $f) panics"
    grep -i stall "$f" | tail -20
    grep -E 'stats:|slow draw|left:|PANIC' "$f" | tail -12
  done
} | out

step 4 "Machine state (heat, speed)"
{
  echo "-- cpu frequencies (kHz), if readable"
  for c in /sys/devices/system/cpu/cpu[0-9]*; do printf '%s %s\n' "${c##*/}" "$(cat $c/cpufreq/scaling_cur_freq 2>/dev/null)"; done | tr '\n' ';'
  echo
  echo "-- temperatures (milli-degrees C), if readable"
  for z in /sys/class/thermal/thermal_zone*; do printf '%s=%s ' "$(cat $z/type 2>/dev/null)" "$(cat $z/temp 2>/dev/null)"; done | head -c 1500
  echo
  echo "battery temp: $(cat /sys/class/power_supply/battery/temp 2>/dev/null)  level: $(cat /sys/class/power_supply/battery/capacity 2>/dev/null)"
} | out

step 5 "Translated-call rate before the test (proot)"
P=/dev/shm/proot-profile.txt
{
  grep '^---' $P 2>/dev/null | tail -4
} | out

# ---- the stall test -------------------------------------------------------------------------------------------
step 6 "Stall test: ${WIN} s idle, tap the button whenever you feel a stall"
snap /tmp/diag-snap1
T0=$(cut -d' ' -f1 /proc/uptime)
: > /tmp/diag-ts
end=$(awk -v t="$T0" -v w="$WIN" 'BEGIN { print t + w }')
while :; do
  read u _ < /proc/uptime
  echo "$u" >> /tmp/diag-ts
  awk -v a="$u" -v b="$end" 'BEGIN { exit !(a >= b) }' && break
  sleep 0.1
done
T1=$(cut -d' ' -f1 /proc/uptime)
snap /tmp/diag-snap2
DUR=$(awk -v a="$T0" -v b="$T1" 'BEGIN { printf "%.1f", b - a }')

step 7 "Analysing stalls"
{
  echo "test length ${DUR} s; this shell looped $(wc -l < /tmp/diag-ts) times (a healthy guest loops about $(awk -v d=$DUR 'BEGIN{printf "%d", d/0.13}') times)"
  echo "-- stalls: moments this loop was frozen for more than 0.35 s (the whole guest was not scheduled)"
  awk 'NR > 1 { g = $1 - p; if (g > 0.35) { n++; t[n] = $1; gp[n] = g; printf "  at %.2f s  lasted %.2f s\n", $1 - T0, g } } { p = $1 }
       END {
         printf "stalls: %d\n", n
         if (n >= 2) {
           for (i = 2; i <= n; i++) { d = t[i] - t[i-1]; s += d; if (min == "" || d < min) min = d; if (d > max) max = d }
           printf "time between stalls: min %.2f  average %.2f  max %.2f s  (a steady value near 3 s means a timer)\n", min, s/(n-1), max
         }
         tot = 0; for (i = 1; i <= n; i++) tot += gp[i]; printf "total time frozen: %.1f s of %.1f s\n", tot, DUR
       }' T0="$T0" DUR="$DUR" /tmp/diag-ts
  echo "-- what you felt (button taps) against what was measured"
  if [ -s "$MARKS" ]; then
    awk -v T0="$T0" 'NR==FNR { if ($1 > 0) m[++nm] = $1; next }
         FNR > 1 { g = $1 - p; if (g > 0.35) { ns++; s[ns] = $1 } } { p = $1 }
         END {
           hit = 0
           for (i = 1; i <= nm; i++) {
             best = 99; for (j = 1; j <= ns; j++) { d = m[i] - s[j]; if (d < 0) d = -d; if (d < best) best = d }
             printf "  tap %d at %.1f s: nearest measured stall %s\n", i, m[i] - T0, (best < 99 ? sprintf("%.1f s away", best) : "none")
             if (best < 2) hit++
           }
           printf "taps matching a measured stall (within 2 s): %d of %d\n", hit, nm
         }' "$MARKS" /tmp/diag-ts
  else
    echo "  no taps recorded"
  fi
} | out

step 8 "Who was busy during the test"
{
  echo "-- processes (threads added up), % of one core over ${DUR} s"
  busiest_proc /tmp/diag-snap1 /tmp/diag-snap2 "$DUR"
  echo "-- busiest single threads"
  busiest /tmp/diag-snap1 /tmp/diag-snap2 "$DUR" 20
  echo "-- context switches (each translated call is about one): kwin and plasmashell"
  for n in kwin_wayland plasmashell; do p=$(pidof1 $n); [ -n "$p" ] && echo "$n: $(grep -E 'voluntary_ctxt_switches' /proc/$p/status | tr '\n' ' ')"; done
} | out

step 9 "Translated calls (proot) after the test"
{
  echo "-- call rate per 5 s window, newest last"
  grep '^---' $P 2>/dev/null | tail -8
  N=$(grep -c '^---' $P 2>/dev/null); S=$((N - 5)); [ $S -lt 1 ] && S=1
  echo "-- busiest calls over the last 6 windows"
  awk -v s=$S '/^---/ { w++ } w >= s' $P 2>/dev/null | awk '/^  call/ { c[$2] += $3 } END { for (k in c) print c[k], k }' | sort -rn | head -8
  echo "-- busiest processes"
  awk -v s=$S '/^---/ { w++ } w >= s' $P 2>/dev/null | awk '/^  proc/ { c[$3] += $4 } END { for (k in c) print c[k], k }' | sort -rn | head -6
  echo "-- busiest paths"
  awk -v s=$S '/^---/ { w++ } w >= s' $P 2>/dev/null | awk '/^  path/ { c[$3] += $2 } END { for (k in c) print c[k], k }' | sort -rn | head -25
} | out

step 10 "Session, logout and clipboard"
{
  export XDG_RUNTIME_DIR=/tmp/box-wayland DBUS_SESSION_BUS_ADDRESS=unix:path=/tmp/box-bus    # this shell is not part of the session: say where it is
  BUS="dbus-send --session --print-reply=literal --dest=org.freedesktop.DBus /org/freedesktop/DBus"
  echo "-- session programs"; ps -eo pid,args 2>/dev/null | grep -E "ksmserver|plasma_session|plasmashell|kwin_wayland|Xwayland|kded6|box-clipboard|wl-copy|wl-paste|boxlogin1" | grep -v grep | cut -c1-140
  echo "-- ICE sockets (ksmserver's session sockets; none = ksmserver is not serving)"; ls -la /tmp/.ICE-unix 2>&1 | head -6
  echo "-- bus names"; $BUS org.freedesktop.DBus.ListNames 2>&1 | tr ' ' '\n' | grep -v '^:' | grep -v '^$' | sort | tr '\n' ' '; echo
  echo "-- logout/shutdown services that start on demand"; $BUS org.freedesktop.DBus.ListActivatableNames 2>&1 | tr ' ' '\n' | grep -iE "logout|shutdown|ksm|login" | sort | tr '\n' ' '; echo
  for f in $(grep -l -iE "logout|shutdown|ksmserver" /usr/share/dbus-1/services/*.service 2>/dev/null); do
    x=$(grep '^Exec=' "$f" | head -1 | cut -d= -f2 | cut -d' ' -f1)
    echo "$f: $(grep -E '^(Name|Exec)' "$f" | tr '\n' ' ')  [program: $(ls -l "$x" 2>&1 | cut -c1-60)]"
  done
  echo "-- can the session hand the bus its environment? (UpdateActivationEnvironment; anonymous login has no uid, which the bus refuses)"
  dbus-update-activation-environment BOX_DIAG_TEST=1 2>&1 | head -2 | cut -c1-220; echo "   exit code of that call: $?"
  echo "-- what an on-demand service gets (starts org.kde.Shutdown, which only waits for a request)"
  $BUS org.freedesktop.DBus.StartServiceByName string:org.kde.Shutdown uint32:0 2>&1 | head -2
  sleep 2; sp=$(pgrep -f plasma-shutdown | head -1); echo "   plasma-shutdown pid: ${sp:-none}"
  [ -n "$sp" ] && tr '\0' '\n' < /proc/$sp/environ | grep -E "^(WAYLAND_DISPLAY|DISPLAY|XDG_RUNTIME_DIR|LD_PRELOAD|QT_QPA_PLATFORM|BOX_DIAG_TEST)=" | sed 's/^/     /'
  echo "-- the window the Log Out button opens first (starts org.kde.LogoutPrompt; it only waits for a request)"
  $BUS org.freedesktop.DBus.StartServiceByName string:org.kde.LogoutPrompt uint32:0 2>&1 | head -2
  sleep 3; gp=$(pgrep -f ksmserver-logout-greeter | head -1); echo "   greeter pid: ${gp:-none (it exited; the bus log below says why)}"
  [ -n "$gp" ] && tr '\0' '\n' < /proc/$gp/environ | grep -E "^(WAYLAND_DISPLAY|QT_QPA_PLATFORM|QT_QUICK_BACKEND|XDG_RUNTIME_DIR|LD_PRELOAD)=" | sed 's/^/     /'
  echo "-- bus log (what on-demand programs print goes here)"; tail -12 /tmp/dbus.log 2>&1 | cut -c1-200
  echo "-- boxlogin1.log"; tail -5 /tmp/login1.log 2>&1
  echo "-- startplasma.log without the kwin_core lines"; grep -v kwin_core /tmp/startplasma.log 2>/dev/null | tail -30 | cut -c1-200
  echo "-- clipboard bridge log"; tail -15 /tmp/clipboard.log 2>&1 | cut -c1-200
  echo "-- wl-copy.log (what wl-copy said the last time Android's text was handed to the desktop)"; head -c 300 /tmp/wl-copy.log 2>&1
  echo "-- Android side of the clipboard bridge (box-clip-android.log: what the app did, and why)"; tail -25 /tmp/box-wayland/box-clip-android.log 2>&1 | cut -c1-200
  echo "-- clipboard tools: $(command -v wl-paste wl-copy | tr '\n' ' ') package: $(apk info -e wl-clipboard 2>&1)"
  export WAYLAND_DISPLAY=wayland-1
  prev=$(timeout 5 wl-paste -n 2>/dev/null)
  (printf 'box-diag test %s' $$ | wl-copy >/dev/null 2>&1 &); sleep 2
  echo "-- clipboard round trip: wl-copy then wl-paste gives: [$(timeout 5 wl-paste -n 2>&1 | head -2)]"
  echo "-- box-clip-out after it (the bridge should have passed the test text on): [$(head -c 80 /tmp/box-wayland/box-clip-out 2>&1)]"
  if [ -n "$prev" ]; then (printf '%s' "$prev" | wl-copy >/dev/null 2>&1 &); fi
  echo "-- chromium flags"; tail -2 /etc/chromium/chromium.conf 2>&1 | cut -c1-200
} | out

rm -f /tmp/diag-snap1 /tmp/diag-snap2 /tmp/diag-ts "$MARKS"
cp "$R" "/root/box-diag-$(date +%Y%m%d-%H%M%S).txt" 2>/dev/null
echo "##PROGRESS $TOTAL/$TOTAL done"
echo "##DONE $R"
