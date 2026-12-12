#!/bin/sh
# Written by Box. Keeps Android's clipboard and the desktop's the same. Started by start-kde.
# The desktop side is Klipper, KDE's clipboard manager (D-Bus org.kde.klipper); the Android side is WaylandActivity, which
# exchanges text with this script through two files:  box-clip-out (desktop -> Android)  and  box-clip-in (Android -> desktop).
D=/tmp/box-wayland
KL="--session --dest=org.kde.klipper /klipper"
pidof klipper >/dev/null 2>&1 || { klipper >/tmp/klipper.log 2>&1 & }

# dbus-send prints a string as three spaces followed by the value: take those off, or an empty clipboard looks like "   ".
get() {
  v=$(dbus-send --print-reply=literal $KL org.kde.klipper.klipper.getClipboardContents 2>/dev/null)
  v=${v#   }
  # Not blank: Klipper's current item, or if it reports none, its newest history entry.
  case "$v" in *[![:space:]]*) ;; *) v=$(dbus-send --print-reply=literal $KL org.kde.klipper.klipper.getClipboardHistoryItem int32:0 2>/dev/null); v=${v#   };; esac
  case "$v" in *[![:space:]]*) printf '%s' "$v";; esac
}

# Wait for Klipper to answer (it starts after the desktop).
i=0
while [ $i -lt 60 ]; do
  dbus-send --print-reply=literal $KL org.kde.klipper.klipper.getClipboardContents >/dev/null 2>&1 && break
  i=$((i + 1)); sleep 2
done

echo "klipper answers: $([ $i -lt 60 ] && echo yes || echo NO) (pid $(pidof klipper)); dbus-send: $(command -v dbus-send)"
last=$(get)          # what is there at the start is not sent anywhere
rm -f /tmp/box-clip-poke
# Klipper announces every change; the periodic check below is the fallback if the announcement does not arrive.
dbus-monitor --session "type='signal',interface='org.kde.klipper.klipper'" 2>/dev/null | while read -r l; do
  case "$l" in *clipboardHistoryUpdated*) : > /tmp/box-clip-poke;; esac
done &

n=0
while :; do
  if [ -f "$D/box-clip-in" ]; then
    in=$(cat "$D/box-clip-in"); rm -f "$D/box-clip-in"
    if [ -n "$in" ] && [ "$in" != "$last" ]; then
      last="$in"; echo "android -> desktop: ${#in} chars"
      dbus-send $KL org.kde.klipper.klipper.setClipboardContents "string:$in" >/dev/null 2>&1
    fi
  fi
  n=$((n + 1))
  if [ -f /tmp/box-clip-poke ] || [ $((n % 8)) -eq 0 ]; then
    rm -f /tmp/box-clip-poke
    cur=$(get)
    [ -z "$cur" ] && [ $((n % 40)) -eq 0 ] && echo "klipper reports an empty clipboard (history: $(dbus-send --print-reply=literal $KL org.kde.klipper.klipper.getClipboardHistoryMenu 2>&1 | cut -c1-80 | tr '\n' ' '))"
    if [ -n "$cur" ] && [ "$cur" != "$last" ]; then
      last="$cur"; echo "desktop -> android: ${#cur} chars"
      printf '%s' "$cur" > "$D/box-clip-out.tmp" && mv "$D/box-clip-out.tmp" "$D/box-clip-out"
    fi
  fi
  sleep 0.25
done
