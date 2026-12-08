#!/bin/sh
# Builds boxlogin1 inside Alpine (musl), like the guest. Usage: build.sh <repo root> <output file>
set -eu
apk add --no-cache build-base dbus-dev pkgconf >/dev/null
gcc -O2 -Wall -Wextra "$1/tools/boxlogin1/boxlogin1.c" -o "$2" $(pkg-config --cflags --libs dbus-1)
