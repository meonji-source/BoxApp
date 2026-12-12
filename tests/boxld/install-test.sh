#!/bin/sh
# Box's own install commands (MainActivity.kt: KDE_CMD, then KDE_APPS_CMD) under boxld in a clean Alpine 3.22: which packages fail,
# and which errors/warnings apk prints on the way. Informational.
set -u
docker rm -f ins >/dev/null 2>&1
docker run --name ins arm64v8/alpine:3.22 true
R=$(mktemp -d); docker export ins | tar -x -C "$R"
chmod 755 out/libboxld.so
mkdir -p "$R/tmp" "$R/root"; chmod 1777 "$R/tmp"
# DNS and the mirror list, as the app prepares them
cp /etc/resolv.conf "$R/etc/resolv.conf" 2>/dev/null || echo "nameserver 8.8.8.8" > "$R/etc/resolv.conf"
cat > "$R/tmp/install.sh" <<'IN'
STUB='if [ -f /usr/bin/fc-cache ] && ! grep -q BOX_STUB /usr/bin/fc-cache; then printf "#!/bin/sh\n# BOX_STUB\nexit 0\n" > /usr/bin/fc-cache; chmod 755 /usr/bin/fc-cache; fi'
KDE="kwin plasma-workspace plasma-desktop plasma-workspace-wallpapers breeze breeze-icons dbus foot font-dejavu xkeyboard-config coreutils"
APPS="systemsettings kscreen dolphin konsole kate kdialog kinfocenter plasma-systemmonitor ark gwenview spectacle kcalc xwayland xkbcomp xdpyinfo xeyes"
apk update 2>&1 | tail -2
echo "=== KDE_CMD (the stub is installed after the first run, like the app does)"
apk add $KDE > /tmp/kde1.log 2>&1; echo "first apk add exit $?"
eval "$STUB"
apk add $KDE > /tmp/kde2.log 2>&1; echo "second apk add exit $?"
echo "--- errors/warnings in the first run"; grep -aiE "error|warning|fail|cannot|denied|not permitted" /tmp/kde1.log | sort | uniq -c | sort -rn | head -40
echo "--- the second run"; tail -5 /tmp/kde2.log
echo "=== KDE_APPS_CMD"
for p in $APPS; do apk info -e $p >/dev/null 2>&1 || apk add $p > /tmp/app-$p.log 2>&1 || { echo "skipped $p"; tail -3 /tmp/app-$p.log; }; done
echo "--- errors/warnings from the apps"; cat /tmp/app-*.log 2>/dev/null | grep -aiE "error|warning|fail|cannot|denied|not permitted" | sort | uniq -c | sort -rn | head -30
echo "=== final state"; apk info -e kwin plasma-desktop plasma-workspace systemsettings dolphin konsole kate xwayland | tr '\n' ' '; echo; apk list -I | wc -l
echo "=== leftover trigger errors (apk audit of the database)"; apk fix --simulate 2>&1 | head -10
IN
env -i PATH=/usr/sbin:/usr/bin:/sbin:/bin HOME=/root BOX_ROOT="$R" BOX_LD="$PWD/out/libboxld.so" BOX_BINDS=/dev:/proc:/sys BOX_CWD=/root \
  timeout 1500 out/libboxld.so /bin/sh /tmp/install.sh
echo "exit $?"
