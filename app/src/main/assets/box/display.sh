#!/bin/sh
# box-display: pick the screen's resolution and refresh rate. Box (the app) writes the choices to /tmp/box-wayland/box-modes
# and applies what this script writes to /tmp/box-wayland/box-request, within a moment, without restarting the desktop.
D=/tmp/box-wayland
M=$D/box-modes
if [ ! -f "$M" ]; then echo "Box is not running a desktop (no $M)" >&2; exit 1; fi
command -v kdialog >/dev/null 2>&1 || apk add kdialog >/dev/null 2>&1
cur=$(sed -n 's/^current //p' "$M")
curres=${cur%@*}
curhz=${cur#*@}

if command -v kdialog >/dev/null 2>&1; then
  set --
  for r in $(sed -n 's/^res //p' "$M"); do
    on=off; [ "$r" = "$curres" ] && on=on
    set -- "$@" "$r" "$r" $on
  done
  res=$(kdialog --title "Display (Box)" --radiolist "Resolution (now $curres)" "$@") || exit 0
  set --
  for h in $(sed -n 's/^hz //p' "$M"); do
    on=off; [ "$h" = "$curhz" ] && on=on
    set -- "$@" "$h" "$h Hz" $on
  done
  hz=$(kdialog --title "Display (Box)" --radiolist "Refresh rate (now $curhz Hz)" "$@") || exit 0
else
  echo "Resolutions:"; sed -n 's/^res /  /p' "$M"; printf "Resolution [%s]: " "$curres"; read res; res=${res:-$curres}
  echo "Refresh rates:"; sed -n 's/^hz /  /p' "$M"; printf "Hz [%s]: " "$curhz"; read hz; hz=${hz:-$curhz}
fi
echo "$res@$hz" > "$D/box-request"
echo "Requested $res at $hz Hz"
