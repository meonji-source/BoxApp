#!/bin/sh
# The sysfs tree behind boxld's stand-in GPU (BOX_DRM=<dir>): what libdrm reads to find a render node and decide what it is.
# boxld serves /dev/dri (a listing), /sys/dev/char/226:128, /sys/class/drm, /sys/devices/platform/box-gpu and /sys/bus/platform from here.
# The links are relative, so the tree works wherever it is put.   usage: drmtree.sh <dir>
set -eu
D=$1
rm -rf "$D"
mkdir -p "$D/devices/platform/box-gpu/drm/renderD128" "$D/bus/platform" "$D/class/drm" "$D/dev/char" "$D/dri"
G=$D/devices/platform/box-gpu
printf 'DRIVER=msm\nOF_NAME=box-gpu\nOF_FULLNAME=/box-gpu\nOF_COMPATIBLE_0=qcom,adreno\nOF_COMPATIBLE_N=1\nMODALIAS=of:Nbox-gpuT(null)Cqcom,adreno\n' > "$G/uevent"
ln -s ../../../bus/platform "$G/subsystem"
printf '226:128\n' > "$G/drm/renderD128/dev"
printf 'MAJOR=226\nMINOR=128\nDEVNAME=dri/renderD128\n' > "$G/drm/renderD128/uevent"
ln -s ../../../../../class/drm "$G/drm/renderD128/subsystem"
ln -s ../.. "$G/drm/renderD128/device"
ln -s ../../devices/platform/box-gpu/drm/renderD128 "$D/class/drm/renderD128"
ln -s ../../devices/platform/box-gpu/drm/renderD128 "$D/dev/char/226:128"
: > "$D/dri/renderD128"        # only its name matters: /dev/dri is listed from here, and stat/open of the node are answered by boxld
