#!/bin/sh
# Builds libboxalsa.so inside Alpine (musl), like the guest. Usage: build.sh <repo root> <output file>
set -eu
apk add --no-cache build-base alsa-lib-dev >/dev/null
gcc -O2 -Wall -Wextra -shared -fPIC -DPIC "$1/tools/boxalsa/boxalsa.c" -o "$2" -lasound -lpthread
