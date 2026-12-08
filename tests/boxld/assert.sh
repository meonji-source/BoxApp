#!/bin/bash
# Assertions for boxld on real arm64, plus a per-call speed comparison with native and proot. Results: /tmp/res.txt
set +e
R=$PWD/root; B=$PWD/out/libboxld.so; res=/tmp/res.txt; : > $res; pass=0; fail=0
run_box() { timeout 120 env -i PATH=/usr/sbin:/usr/bin:/sbin:/bin HOME=/root BOX_ROOT=$R BOX_LD=$B BOX_BINDS=/dev:/proc:/sys BOX_CWD=/root $B /bin/sh -c "$1" 2>&1; }
t() { out=$(run_box "$3"); rc=$?
  if [ $rc -eq 0 ] && printf '%s\n' "$out" | grep -q -- "$2"; then echo "PASS  $1" >> $res; pass=$((pass+1))
  else echo "FAIL  $1 (rc=$rc): $(printf '%s' "$out" | tail -4 | tr '\n' '|' | cut -c1-300)" >> $res; fail=$((fail+1)); fi; }
t "echo" '^hello$' 'echo hello'
t "fake root uid 0" '^0$' 'id -u'
t "absolute symlink /bin/sh" 'busybox' 'readlink /bin/sh'
t "guest /etc visible" '^3\.22' 'cat /etc/alpine-release'
t "nested sh (exec)" '^nested$' 'sh -c "echo nested"'
t "shebang script" 'script ok' 'printf "#!/bin/sh\necho script ok\n" > /tmp/s.sh; chmod +x /tmp/s.sh; /tmp/s.sh'
t "background jobs and wait" '^done$' 'for i in 1 2 3 4 5; do (echo $i >/dev/null) & done; wait; echo done'
t "cwd is /root" '^/root$' 'pwd'
t "dotdot cannot escape the root" 'alpine' 'cd /; cat ../../../../etc/alpine-release'
t "apk add (downloads, hard links)" '^ELF\|ELF' 'apk add --no-cache file >/dev/null 2>&1; file /bin/busybox'
t "apk add build-base" '^ok$' 'apk add --no-cache build-base >/tmp/apk.out 2>&1 && echo ok || tail -3 /tmp/apk.out'
t "compile and run a program" '^hi$' 'printf "int puts(const char*);int main(){puts(\"hi\");return 0;}" > /tmp/a.c; gcc /tmp/a.c -o /tmp/a && /tmp/a'
t "threads (pthread program)" '^threads ok$' 'printf "#include <pthread.h>\n#include <stdio.h>\n#include <fcntl.h>\n#include <unistd.h>\nstatic void*f(void*a){int fd=open(\"/etc/alpine-release\",0);if(fd<0)return (void*)1;close(fd);return 0;}\nint main(){pthread_t t[4];void*r;int bad=0;for(int i=0;i<4;i++)pthread_create(&t[i],0,f,0);for(int i=0;i<4;i++){pthread_join(t[i],&r);if(r)bad=1;}puts(bad?\"threads bad\":\"threads ok\");}" > /tmp/t.c; gcc -pthread /tmp/t.c -o /tmp/t && /tmp/t'
t "fork + exec many" '^5000$' 'n=0; while [ $n -lt 5000 ]; do /bin/true; n=$((n+1)); done; echo $n'
echo "--- $pass passed, $fail failed" >> $res
# ---- speed: one metadata call per loop turn (the shell builtin [ -e ] is a single newfstatat/faccessat), minus start-up
N=40000; LOOP="i=0; while [ \$i -lt $N ]; do [ -e /etc/alpine-release ]; i=\$((i+1)); done"
us() { s=$(date +%s%N); "$@" >/dev/null 2>&1; e=$(date +%s%N); echo $(( (e - s) / 1000 )); }
nat0=$(us docker run --rm arm64v8/alpine:3.22 sh -c true);     nat=$(us docker run --rm arm64v8/alpine:3.22 sh -c "$LOOP")
box0=$(us run_box true);                                         box=$(us run_box "$LOOP")
pr="proot -0 -r $R -w /root -b /dev -b /proc -b /sys"
prt0=$(us env -i PATH=/usr/bin:/bin $pr /bin/sh -c true);        prt=$(us env -i PATH=/usr/bin:/bin $pr /bin/sh -c "$LOOP")
prn0=$(us env -i PATH=/usr/bin:/bin PROOT_NO_SECCOMP=1 $pr /bin/sh -c true); prn=$(us env -i PATH=/usr/bin:/bin PROOT_NO_SECCOMP=1 $pr /bin/sh -c "$LOOP")
per() { awk -v a="$1" -v b="$2" -v n=$N 'BEGIN{printf "%.2f", (a-b)/n}'; }
echo "--- speed, microseconds per loop turn (one stat-like call + shell arithmetic), real arm64 CI runner, $N turns" >> $res
echo "native (docker):           $(per $nat $nat0)" >> $res
echo "boxld:                     $(per $box $box0)" >> $res
echo "proot (seccomp on):        $(per $prt $prt0)" >> $res
echo "proot (PROOT_NO_SECCOMP):  $(per $prn $prn0)" >> $res
msg=$(sed 's/%/%25/g;s/\r//g' $res | sed ':a;N;$!ba;s/\n/%0A/g')
echo "::notice title=boxld-check::$msg"
