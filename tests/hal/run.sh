#!/bin/sh
# HAL golden matrix: every consumer x question answer must equal tests/hal/expected.txt, in both build modes of box_hal.h.
# Update after an intended rule change:  sh tests/hal/run.sh --update
set -eu
cd "$(dirname "$0")"
CC=${CC:-cc}
fail=0
for mode in hosted freestanding; do
  flags=""; [ "$mode" = freestanding ] && flags="-DHAL_FREESTANDING"
  $CC -Wall -Werror -Wno-unused-function $flags -o /tmp/hal-matrix-$mode matrix.c
  /tmp/hal-matrix-$mode > /tmp/hal-got-$mode.txt
done
cmp -s /tmp/hal-got-hosted.txt /tmp/hal-got-freestanding.txt || { echo "FAIL: hosted and freestanding builds answer differently"; diff /tmp/hal-got-hosted.txt /tmp/hal-got-freestanding.txt; exit 1; }
if [ "${1:-}" = --update ]; then cp /tmp/hal-got-hosted.txt expected.txt; echo "expected.txt updated"; exit 0; fi
if diff -u expected.txt /tmp/hal-got-hosted.txt > /tmp/hal-diff.txt; then echo "HAL matrix ok ($(grep -c ' = layer' expected.txt) cells)"; else
  echo "FAIL: these cells changed (- expected, + got):"; grep '^[-+][a-z*]' /tmp/hal-diff.txt; exit 1; fi
