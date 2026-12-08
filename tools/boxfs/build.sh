#!/bin/sh
# Builds libboxfs.so inside Alpine (musl), like the guest. Usage: build.sh <repo root> <output file>
set -eu
apk add --no-cache build-base >/dev/null
gcc -O2 -Wall -Wextra -shared -fPIC "$1/tools/boxfs/boxfs.c" -o "$2" -ldl -lpthread
