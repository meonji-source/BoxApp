#!/bin/sh
# Runs inside arm64 Alpine (same release as the app's preset), from the repo root.
# Builds the guest test programs into out/ and runs them on Mesa's software Vulkan driver.
set -eu
apk add --no-cache build-base glslang vulkan-headers vulkan-loader-dev mesa-dev mesa-egl mesa-gles \
    mesa-dri-gallium mesa-vulkan-swrast
glslang -V --vn spv -o /tmp/compute.spv.h tests/gpu/compute.comp
gcc -O2 -Wall -I/tmp tests/gpu/gputest_vk.c -o out/libgputest_vk.so -lvulkan
gcc -O2 -Wall tests/gpu/gputest_gl.c -o out/libgputest_gl.so -lEGL -lGLESv2
gcc -O2 -Wall -shared -fPIC tests/gpu/sigdump.c -o out/libgputest_sigdump.so
gcc -O2 -Wall -I/tmp tests/gpu/dmabuf_vk.c -o out/libgputest_dmabuf.so -lvulkan
gcc -O2 -Wall -I/tmp tests/gpu/ahb_client.c -o out/libgputest_ahbclient.so -lvulkan
gcc -O2 -Wall tests/gpu/dmaheap.c -o out/libgputest_dmaheap.so
gcc -O2 -Wall -I/tmp tests/gpu/egl_dmabuf.c -o out/libgputest_egldmabuf.so -lvulkan -lEGL -lGLESv2
gcc -O2 -Wall tests/gpu/gbm_dmabuf.c -o out/libgputest_gbm.so -lEGL -lGLESv2 -ldl
gcc -O2 -Wall tests/gpu/gbm_send.c -o out/libgputest_gbmsend.so -lEGL -lGLESv2 -ldl
sh tools/boxgbm/build.sh "$PWD" out/libboxgbm.so
sh tools/boxalsa/build.sh "$PWD" out/libboxalsa.so
sh tools/boxfs/build.sh "$PWD" out/libboxfs.so
sh tools/boxlogin1/build.sh "$PWD" out/libboxlogin1.so
sh tools/boxroot/build.sh "$PWD" out/libboxld.so
chmod 755 out/libboxld.so out/libboxgbm.so out/libboxalsa.so out/libboxfs.so out/libboxlogin1.so out/libgputest_ahbclient.so out/libgputest_dmabuf.so out/libgputest_dmaheap.so out/libgputest_egldmabuf.so out/libgputest_gbm.so out/libgputest_gbmsend.so out/libgputest_vk.so out/libgputest_gl.so out/libgputest_sigdump.so
export VK_ICD_FILENAMES="$(ls /usr/share/vulkan/icd.d/lvp_icd*.json | head -1)"
out/libgputest_vk.so
LIBGL_ALWAYS_SOFTWARE=1 MESA_LOADER_DRIVER_OVERRIDE=zink GALLIUM_DRIVER=zink out/libgputest_gl.so
# The crash reporter must name a library and offset.
LD_PRELOAD="$PWD/out/libgputest_sigdump.so" sh -c 'kill -ILL $$' 2>&1 | tee /dev/stderr | grep -q "in /lib/ld-musl"
