#!/bin/sh
# The files behind boxld's stand-in framebuffer (BOX_FB=<dir>), same content as Guest.splashDir in the app:
#   fb0       the pixels, W*H*4 bytes (opened as /dev/fb0 by the guest, mapped by the app)
#   fb0.geom  "W H"
#   bgrt/     served as /sys/firmware/acpi/bgrt: the firmware boot logo Plymouth's bgrt theme draws (a BMP) and where
# usage: fbtree.sh <dir> <W> <H> [bmp] [x] [y]   (the app writes the real Xiaomi logo as the bmp; without one a 2x2 test picture is made)
set -eu
D=$1; W=$2; H=$3
mkdir -p "$D/bgrt"
rm -f "$D/fb0"
: > "$D/fb0"
truncate -s $((W * H * 4)) "$D/fb0"
printf '%s %s\n' "$W" "$H" > "$D/fb0.geom"
if [ "${4:-}" ]; then cp "$4" "$D/bgrt/image"; else
python3 - "$D/bgrt/image" <<'PY'
import struct, sys
w = h = 2
row = b"\x00\x00\xff" * w          # blue, green, red: red pixels
row += b"\x00" * ((4 - len(row) % 4) % 4)
pix = row * h
open(sys.argv[1], "wb").write(b"BM" + struct.pack("<IHHI", 14 + 40 + len(pix), 0, 0, 14 + 40) + struct.pack("<IiiHHIIiiII", 40, w, h, 1, 24, 0, len(pix), 2835, 2835, 0, 0) + pix)
PY
fi
printf '1\n' > "$D/bgrt/status"
printf '0\n' > "$D/bgrt/type"
printf '1\n' > "$D/bgrt/version"
printf '%s\n' "${5:-0}" > "$D/bgrt/xoffset"
printf '%s\n' "${6:-0}" > "$D/bgrt/yoffset"
