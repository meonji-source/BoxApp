#!/bin/sh
# Builds a static proot 5.4.0 for arm64 inside Alpine edge, as Alpine does, plus one fix:
# the readlink-proc2 patch stops proot 5.4.0 aborting (and killing every guest process) when a program
# readlinks a direct child of /proc. Also: the arm64 syscall table lacks faccessat2 (439), so proot never rewrites its path. musl uses
# faccessat2 for eaccess(), so programs such as weston-flower (via libxkbcommon) then look for
# files at the Android path instead of inside the system and fail with "No such file or directory".
# link2symlink-arm64: --link2symlink emulates hard links (Android forbids them). It turned linkat() into the symlink()
# syscall, which arm64 lacks, so every hard link failed ("apk add gcc: Failed to create ..."); and it pointed every
# translated path at the link's content, so rename()/unlink() of a link name acted on the shared content.
set -eu
[ -f "$1" ] || : > "$1"
OUT=$(realpath "$1")
cd "$(dirname "$0")"; HERE=$PWD
apk add --no-cache build-base bsd-compat-headers linux-headers talloc-dev talloc-static uthash-dev libarchive-dev patch
mkdir -p /tmp/src && cd /tmp/src
wget -q -O proot.tar.gz https://github.com/proot-me/proot/archive/v5.4.0/proot-5.4.0.tar.gz
echo "c4d7b7428758c0d8f6a89ecaa01d1d7d5d9663a84b7e730e8160bc2a2385a7e278589f5dd86f5cd4f8e0736f09b3097b9efea7814096fd2d28e6032435b9ee63  proot.tar.gz" | sha512sum -c -
tar xzf proot.tar.gz --strip-components=1
for p in fix-basename clone3 gcc15 readlink-proc2 link2symlink-arm64 profile; do patch -p1 < "$HERE/$p.patch"; done
sed -i 's/^\t\[ 291 \] = PR_statx,$/&\n\t[ 439 ] = PR_faccessat2,/' src/syscall/sysnums-arm64.h
grep -q 'PR_faccessat2' src/syscall/sysnums-arm64.h
export CFLAGS="-O2"
make -C src proot V=1 VERSION=5.4.0 LDFLAGS="-static -ltalloc"
strip src/proot
cp src/proot "$OUT"
