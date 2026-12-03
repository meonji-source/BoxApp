#!/bin/sh
# End-to-end test of boxd against a throw-away unit directory. Usage: integration.sh path/to/boxd
set -eu
BOXD=$(readlink -f "${1:-target/debug/boxd}")
T=$(mktemp -d)
export BOXD_UNIT_DIRS="$T/units" BOXD_ENABLE_DIR="$T/enable" BOXD_RUN_DIR="$T/run" BOXD_LOG_DIR="$T/log"
mkdir -p "$T/units" "$T/enable" "$T/bin"
ln -s "$BOXD" "$T/bin/systemctl"; ln -s "$BOXD" "$T/bin/journalctl"
export PATH="$T/bin:$PATH"
fail() { echo "FAIL: $*"; systemctl status app 2>&1 | head;  [ -f "$T/daemon.out" ] && cat "$T/daemon.out"; kill "$DPID" 2>/dev/null || true; exit 1; }
check() { [ "$1" = "$2" ] || fail "$3: expected '$2' got '$1'"; }

cat > "$T/units/db.service" <<U
[Unit]
Description=Fake database
[Service]
ExecStart=/bin/sh -c 'echo db up; exec sleep 300'
[Install]
WantedBy=multi-user.target
U
cat > "$T/units/app.service" <<U
[Unit]
Description=App
Requires=db.service
After=db.service
[Service]
Environment=GREETING=hello
ExecStart=/bin/sh -c 'echo \$GREETING from app; exec sleep 300'
[Install]
WantedBy=multi-user.target
U
cat > "$T/units/flaky.service" <<U
[Service]
ExecStart=/bin/sh -c 'echo crash; exit 1'
Restart=on-failure
RestartSec=0.2
StartLimitBurst=3
U
cat > "$T/units/once.service" <<U
[Service]
Type=oneshot
ExecStart=/bin/sh -c 'echo ran once'
U
cat > "$T/units/ignore-term.service" <<U
[Service]
ExecStart=/bin/sh -c 'trap "" TERM; while :; do sleep 1; done'
TimeoutStopSec=1
U

# works without the daemon
check "$(systemctl is-enabled app.service)" disabled "is-enabled before"
systemctl enable db app >/dev/null
check "$(systemctl is-enabled app)" enabled "is-enabled after"
systemctl disable app >/dev/null
check "$(systemctl is-enabled app)" disabled "is-enabled after disable"
systemctl enable app >/dev/null   # leave enabled for the boot test

"$BOXD" daemon > "$T/daemon.out" 2>&1 &
DPID=$!
for i in $(seq 50); do [ -S "$T/run/boxd.sock" ] && break; sleep 0.1; done
sleep 1   # default target starts the enabled units

check "$(systemctl is-active db)" active "db started by target"
check "$(systemctl is-active app)" active "app started by target"
journalctl -u app --no-pager -o cat | grep -q "hello from app" || fail "app log / Environment"
journalctl -u db --no-pager | grep -q "db\[[0-9]*\]: db up" || fail "journal format"

systemctl stop db
check "$(systemctl is-active app)" inactive "stopping db stops app (Requires)"
systemctl start app
check "$(systemctl is-active db)" active "starting app starts db"

systemctl restart db
check "$(systemctl is-active db)" active "restart"

systemctl start once
check "$(systemctl is-active once)" inactive "oneshot ends inactive"
journalctl -u once -o cat | grep -q "ran once" || fail "oneshot log"

systemctl start flaky || true
sleep 2
check "$(systemctl is-active flaky || true)" failed "start limit -> failed"
systemctl status flaky | grep -q "start-limit-hit" || fail "status shows result"

systemctl start ignore-term
t0=$(date +%s)
systemctl stop ignore-term
[ $(( $(date +%s) - t0 )) -le 4 ] || fail "SIGKILL after TimeoutStopSec"
check "$(systemctl is-active ignore-term || true)" inactive "killed"

systemctl start app
systemctl status app | grep -q "Active: active (running)" || fail "status text"
systemctl show -p MainPID --value app | grep -qE '^[1-9][0-9]*$' || fail "show MainPID"

systemctl list-plain | grep -q "^app.service	active	running	App$" || fail "list-plain"

systemctl poweroff
sleep 1
kill -0 "$DPID" 2>/dev/null && fail "daemon should exit on poweroff"
pgrep -f "sleep 300" >/dev/null && fail "services should be gone after poweroff"
rm -rf "$T"
echo "boxd integration: OK"
