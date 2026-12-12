#!/bin/sh
# Builds boxld, the proot replacement: freestanding static arm64, linked high so a guest ET_EXEC never collides with it.
# usage: build.sh <repo> <out>   (CC defaults to gcc; works with clang --target=aarch64-linux-gnu -fuse-ld=lld too)
set -eu
REPO=$1; OUT=$2
${CC:-gcc} -O2 -static -nostdlib -ffreestanding -fno-builtin -fno-stack-protector ${LOOPFLAG--fno-tree-loop-distribute-patterns} \
  -fno-asynchronous-unwind-tables -mno-outline-atomics -fno-pie -no-pie -Wall -Wno-unused-function \
  ${BASEFLAG--Wl,-Ttext-segment=0x6000000000} -Wl,-z,norelro -Wl,--build-id=none -o "$OUT" "$REPO/tools/boxroot/boxld.c"
