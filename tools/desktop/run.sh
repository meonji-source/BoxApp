#!/bin/sh
# Runs a nested desktop (labwc) as a client of our compositor, in Alpine 3.22, for CI.
set -eu
exec docker run --rm -v "$XDG_RUNTIME_DIR:$XDG_RUNTIME_DIR" -e XDG_RUNTIME_DIR -e WAYLAND_DISPLAY box-desktop-test "$@"
