#!/bin/sh
# Builds libboxvk.so (the Vulkan layer) inside Alpine (musl), like the guest. Usage: build.sh <repo root> <output file>
set -eu
apk add --no-cache build-base vulkan-headers >/dev/null
gcc -O2 -Wall -Wextra -Werror -shared -fPIC -fvisibility=hidden "$1/tools/boxvk/boxvk.c" -o "$2" -lpthread
