#!/bin/bash
# Does KWin stay up under boxld, the same way it does plainly? (exit 124 from timeout = still running when time ran out)
set +e
docker rm -f kw >/dev/null 2>&1
docker run --name kw arm64v8/alpine:3.22 sh -c 'apk add --no-cache kwin dbus qt6-qtbase >/dev/null 2>&1; apk info -e kwin' > /tmp/kwver.txt 2>&1
docker commit kw kwimg >/dev/null
R=$PWD/kroot; mkdir -p $R; docker export kw | tar -x -C $R; mkdir -p $R/tmp/rt $R/root; chmod 700 $R/tmp/rt; chmod 755 out/libboxld.so
ARGS="--virtual --socket kt --no-lockscreen --no-global-shortcuts"
docker run --rm -e XDG_RUNTIME_DIR=/tmp/rt -e KWIN_COMPOSE=Q kwimg sh -c "mkdir -p /tmp/rt; chmod 700 /tmp/rt; timeout 15 kwin_wayland $ARGS" > /tmp/plain.log 2>&1; prc=$?
env -i PATH=/usr/sbin:/usr/bin:/sbin:/bin HOME=/root XDG_RUNTIME_DIR=/tmp/rt KWIN_COMPOSE=Q BOX_ROOT=$R BOX_LD=$PWD/out/libboxld.so BOX_BINDS=/dev:/proc:/sys BOX_CWD=/root BOX_TRACE=$R/tmp/trace.txt \
  timeout 15 out/libboxld.so /bin/sh -c "kwin_wayland $ARGS" > /tmp/box.log 2>&1; brc=$?
{
  echo "kwin: $(cat /tmp/kwver.txt | tail -1)"
  echo "plain  kwin_wayland: exit $prc $( [ $prc -eq 124 ] && echo '(still running after 15 s: OK)' || echo '(EXITED EARLY)')"
  echo "boxld  kwin_wayland: exit $brc $( [ $brc -eq 124 ] && echo '(still running after 15 s: OK)' || echo '(EXITED EARLY)')"
  echo "--- plain log (last 6):"; tail -6 /tmp/plain.log
  echo "--- boxld log (last 12):"; tail -12 /tmp/box.log
  echo "--- boxld trace, failures other than library search (last 12):"; grep -v " 56 -2 /lib/\| 56 -2 /usr/local/lib/\| 56 -2 /opt/" $R/tmp/trace.txt 2>/dev/null | tail -12
} > /tmp/kres.txt
msg=$(sed 's/%/%25/g;s/\r//g' /tmp/kres.txt | cut -c1-220 | sed ':a;N;$!ba;s/\n/%0A/g')
echo "::notice title=kwin-check::$msg"
