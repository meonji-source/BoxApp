#!/bin/sh
# Written by Box. Keeps Android's clipboard and the desktop's the same. Started by start-kde.
# The desktop side is KWin's own clipboard, reached with wl-paste / wl-copy (Wayland "data control"). Klipper's D-Bus interface is
# not used: tested against a running Plasma session, it neither saw what a program copied nor set what a program pastes.
# The Android side is WaylandActivity, which exchanges text with this script through two files:
#   box-clip-out (desktop -> Android)   box-clip-in (Android -> desktop)
D=/tmp/box-wayland
RT="${XDG_RUNTIME_DIR:-/tmp}"
SOCK="${BOX_KWIN_SOCK:-wayland-1}"
export XDG_RUNTIME_DIR="$RT" WAYLAND_DISPLAY="$SOCK"
command -v wl-paste >/dev/null 2>&1 || apk add --no-cache wl-clipboard >/dev/null 2>&1

i=0
while [ ! -S "$RT/$SOCK" ] && [ $i -lt 120 ]; do i=$((i + 1)); sleep 1; done
echo "KWin socket: $([ -S "$RT/$SOCK" ] && echo up || echo MISSING) ($SOCK); wl-paste: $(command -v wl-paste || echo missing)"

# The current text on the desktop; empty when there is none ("Nothing is copied") or it is not text. "wl-paste -t text/plain" cannot be
# used: tested, it answers "not available as requested type" for text that a plain "wl-paste" returns. So the plain call is used, and
# anything with control bytes in it (a copied picture: PNG and JPEG data have them in the first bytes) is dropped, not sent as text.
get() {
  v=$(timeout 3 wl-paste -n 2>/dev/null | head -c 200000)
  w=$(printf '%s' "$v" | tr -d '\n\t\r')
  case "$w" in *[[:cntrl:]]*) return;; esac
  printf '%s' "$v"
}

last=$(get)          # what is there at the start is not sent anywhere
while :; do
  if [ -f "$D/box-clip-in" ]; then
    in=$(cat "$D/box-clip-in"); rm -f "$D/box-clip-in"
    if [ -n "$in" ] && [ "$in" != "$last" ]; then
      last="$in"; echo "android -> desktop: ${#in} chars"
      # wl-copy stays running to serve the text to whoever pastes, so it goes to the background with its output out of the way.
      printf '%s' "$in" | wl-copy >/tmp/wl-copy.log 2>&1 &
    fi
  fi
  cur=$(get)
  if [ -n "$cur" ] && [ "$cur" != "$last" ]; then
    last="$cur"; echo "desktop -> android: ${#cur} chars"
    printf '%s' "$cur" > "$D/box-clip-out.tmp" && mv "$D/box-clip-out.tmp" "$D/box-clip-out"
  fi
  sleep 0.5
done
