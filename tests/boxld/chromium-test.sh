#!/bin/sh
# Chromium under boxld in a clean Alpine, headless: which package set and flags give a rendered page (and which end in
# "GPU process isn't usable"). Informational. Every combination is run once and prints whether the screenshot exists.
set -u
docker rm -f chr >/dev/null 2>&1
docker run --name chr arm64v8/alpine:3.22 sh -c 'apk add --no-cache chromium mesa-vulkan-swrast mesa-dri-gallium mesa-gbm vulkan-loader font-dejavu >/dev/null 2>&1; apk info -e chromium mesa-vulkan-swrast mesa-dri-gallium; chromium --version; ls /usr/share/vulkan/icd.d/ 2>&1; ls /etc/chromium 2>&1'
R=$(mktemp -d); docker export chr | tar -x -C "$R"
chmod 755 out/libboxld.so
mkdir -p "$R/tmp" "$R/root"; chmod 1777 "$R/tmp"
cat > "$R/tmp/c.sh" <<'IN'
export HOME=/root XDG_RUNTIME_DIR=/tmp/rt; mkdir -p /tmp/rt; chmod 700 /tmp/rt
run() { # name, env..., -- flags
  name=$1; shift; rm -f /tmp/s.png
  envs=""; while [ "$1" != "--" ]; do envs="$envs $1"; shift; done; shift
  echo "=== $name  [$envs] flags: $*"
  env $envs timeout 90 chromium --no-sandbox --headless=new --screenshot=/tmp/s.png --window-size=400,300 "$@" about:blank >/tmp/c.log 2>&1
  echo "exit $?  screenshot: $([ -s /tmp/s.png ] && echo YES || echo no)"
  grep -aiE "GPU process|gpu_|Vulkan|ANGLE|swiftshader|Extension not supported|FATAL|isn't usable|drm" /tmp/c.log | sort | uniq -c | sort -rn | head -6 | cut -c1-200
}
run default                      -- 
run disable-gpu                  -- --disable-gpu
run angle-swiftshader            -- --use-gl=angle --use-angle=swiftshader
run angle-vulkan-lvp  VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.aarch64.json -- --use-gl=angle --use-angle=vulkan --enable-features=Vulkan
run disable-gpu-lvp   VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.aarch64.json -- --disable-gpu
run swgl-in-process   -- --disable-gpu --disable-gpu-compositing --disable-software-rasterizer
run in-process-gpu    -- --in-process-gpu --disable-gpu
run mesa-gl-egl       LIBGL_ALWAYS_SOFTWARE=1 -- --use-gl=egl --ignore-gpu-blocklist
run gl-disabled       -- --disable-gpu --use-gl=disabled
IN
env -i PATH=/usr/sbin:/usr/bin:/sbin:/bin HOME=/root BOX_ROOT="$R" BOX_LD="$PWD/out/libboxld.so" BOX_BINDS=/dev:/proc:/sys BOX_CWD=/root \
  timeout 1100 out/libboxld.so /bin/sh /tmp/c.sh
echo "exit $?"
