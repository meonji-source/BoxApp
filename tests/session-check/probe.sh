#!/bin/sh
# What Alpine's KDE packages ship for the login splash, the Leave buttons (log out, restart, shut down) and the lock screen,
# and what each piece asks of the system. Nothing here may stop the script: a missing file is an answer.
h() { echo; echo "=== $*"; }
apk add --no-cache plasma-workspace plasma-desktop kwin >/tmp/apk.log 2>&1 || { echo "apk add failed:"; tail -8 /tmp/apk.log; }

h "versions"
apk info -v | grep -E '^(plasma-workspace|plasma-desktop|kwin|kscreenlocker|breeze|ksmserver|kglobalacceld|powerdevil|linux-pam|libplasma)-[0-9]'
h "kscreenlocker / linux-pam installed, and who needs them"
apk info -e kscreenlocker || echo "kscreenlocker: NOT installed"
apk info -r kscreenlocker 2>/dev/null | head -4
apk info -e linux-pam || echo "linux-pam: NOT installed"

h "D-Bus service files (name and Exec) for splash, logout, shutdown, screen saver, lock"
for f in /usr/share/dbus-1/services/* /usr/share/dbus-1/system-services/*; do
  [ -f "$f" ] || continue
  case "$f" in *[Ss]hutdown*|*[Ll]ogout*|*[Ss]plash*|*[Ss]creen[Ss]aver*|*[Ll]ock*|*ksmserver*|*[Ss]ession*|*[Pp]lasmashell*|*kglobal*|*[Pp]ower*|*KWin*)
    echo "-- $f"; grep -E '^(Name|Exec|User|SystemdService)=' "$f";; esac
done

h "binaries that matter, with their package"
for b in ksplashqml plasma-shutdown ksmserver ksmserver-logout-greeter startplasma-wayland startplasma-x11 plasma_session plasma-session \
         kscreenlocker_greet kcminit kcminit_startup kwin_wayland kwin_wayland_wrapper kactivitymanagerd kglobalacceld plasma-fallback-session-save; do
  p=$(find /usr /bin /sbin -name "$b" -type f 2>/dev/null | head -1)
  if [ -n "$p" ]; then echo "$b: $p  [$(apk info -W "$p" 2>/dev/null | tail -1 | sed 's/.*is owned by //')]"; else echo "$b: MISSING"; fi
done

h "what the helpers link against (missing libraries show as 'not found')"
for p in $(find /usr -name plasma-shutdown -o -name ksmserver-logout-greeter -o -name ksplashqml -o -name kscreenlocker_greet 2>/dev/null | head -4); do
  echo "-- $p"; ldd "$p" 2>&1 | grep -i -E "not found|systemd|logind|elogind|pam|screenlock|ksmserver|kidletime" | head -8
done

h "D-Bus names and interfaces named inside each helper"
for p in $(find /usr -name plasma-shutdown -o -name ksmserver-logout-greeter -o -name ksplashqml 2>/dev/null | head -3); do
  echo "-- $p"; grep -a -o -E 'org\.(kde|freedesktop)\.[A-Za-z0-9_.]+' "$p" | sort -u | head -30
done
h "kwin: lock screen and idle integration"
grep -a -o -E 'org\.(kde|freedesktop)\.(ScreenSaver|screensaver|kscreenlocker|KScreenLocker|login1)[A-Za-z0-9_.]*' /usr/bin/kwin_wayland 2>/dev/null | sort -u | head
ldd /usr/bin/kwin_wayland 2>&1 | grep -i -E "screenlock|logind|systemd|pam|not found" | head

h "splash themes and their Splash.qml"
find /usr/share/plasma/look-and-feel -name Splash.qml 2>/dev/null | head -5
cat /usr/share/plasma/look-and-feel/org.kde.breeze.desktop/metadata.json 2>/dev/null | head -12
h "startplasma-wayland: how it starts the splash"
p=$(find /usr -name startplasma-wayland -type f | head -1); [ -n "$p" ] && grep -a -o -E 'ksplash[A-Za-z0-9_.-]*|plasma-shutdown|ksmserver[A-Za-z_-]*|kcminit[A-Za-z_-]*|org\.kde\.KSplash[A-Za-z.]*|plasma_session|login1' "$p" | sort | uniq -c | head -20

h "PAM services for the lock screen"
ls /etc/pam.d 2>&1 | head
h "KDE config keys that skip the logout confirmation"
grep -a -o -E 'confirmLogout|ksmserverrc|offerShutdown|loginMode|excludeApps' /usr/bin/plasma-shutdown /usr/lib/libexec/ksmserver-logout-greeter /usr/libexec/ksmserver-logout-greeter 2>/dev/null | sort -u | head
echo; echo "=== done"
exit 0
