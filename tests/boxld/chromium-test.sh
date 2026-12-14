#!/bin/sh
# Chromium under boxld in a clean Alpine, headless: which package set and flags give a rendered page (and which end in
# "GPU process isn't usable"). Informational. Every combination is run once and prints whether the screenshot exists.
set -u
docker rm -f chr >/dev/null 2>&1
docker run --name chr arm64v8/alpine:3.22 sh -c 'apk add --no-cache chromium mesa-vulkan-swrast mesa-dri-gallium mesa-gbm vulkan-loader vulkan-tools font-dejavu xvfb xwd imagemagick >/dev/null 2>&1; apk info -e chromium mesa-vulkan-swrast mesa-dri-gallium; chromium --version; ls /usr/share/vulkan/icd.d/ 2>&1; ls /etc/chromium 2>&1; ls /usr/lib/chromium | grep -iE "vk|vulkan|swift|angle|egl|gles"; cat /etc/chromium/chromium.conf 2>&1 | head -20'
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
# diagnostics: what does the Vulkan loader see?
echo "=== vulkaninfo (lvp)"; VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.aarch64.json vulkaninfo --summary 2>&1 | head -25 | cut -c1-160
echo "=== vulkaninfo extensions (lvp)"; VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.aarch64.json vulkaninfo 2>&1 | grep -E "VK_KHR_(xcb|xlib|wayland)?_?surface" | head -5
# a real display: Xvfb + x11 ozone, WITHOUT the GLX extension (Xwayland on the device has none: ANGLE says "GLX is not present"), screenshot of the root window
Xvfb :99 -screen 0 800x600x24 -extension GLX >/tmp/xvfb.log 2>&1 &
sleep 2; export DISPLAY=:99
xrun() { # name, env..., -- flags
  name=$1; shift; envs=""; while [ "$1" != "--" ]; do envs="$envs $1"; shift; done; shift
  echo "=== X11 $name  [$envs] flags: $*"
  rm -f /tmp/x.png
  env $envs chromium --no-sandbox --ozone-platform=x11 --user-data-dir=/tmp/ud-$name --window-size=700,500 --window-position=0,0 "$@" 'data:text/html,<body style="background:red"><h1>BOXTEST</h1>' >/tmp/c.log 2>&1 &
  CP=$!; sleep 14
  echo "red page fraction of the screen: $(xwd -root -silent 2>/dev/null | convert xwd:- -fuzz 20% -fill white -opaque red -fill black +opaque white -negate -format '%[fx:mean]' info: 2>/dev/null)"
  echo "chromium alive: $(kill -0 $CP 2>/dev/null && echo yes || echo NO)"
  pkill -f ud-$name; sleep 1
  grep -aiE "GPU process|Vulkan|ANGLE|Extension not supported|FATAL|isn't usable|drm|EGL" /tmp/c.log | sort | uniq -c | sort -rn | head -5 | cut -c1-200
}
# the line Box writes into /etc/chromium/chromium.conf (start-kde.sh; it selects Wayland, which this X11 test overrides per run)
printf '%s\n' 'CHROMIUM_FLAGS="$CHROMIUM_FLAGS --no-sandbox --ozone-platform=wayland --use-gl=angle --use-angle=gles"; if [ -e /dev/dri/renderD128 ]; then CHROMIUM_FLAGS="$CHROMIUM_FLAGS --render-node-override=/dev/dri/renderD128"; else CHROMIUM_FLAGS="$CHROMIUM_FLAGS --disable-gpu-compositing"; fi # box-flags' >> /etc/chromium/chromium.conf
xrun box-conf-only           -- 
xrun gles                    -- --use-gl=angle --use-angle=gles
xrun gl-egl                  -- --use-gl=angle --use-angle=gl-egl
xrun disable-gpu             -- --disable-gpu
xrun disable-gpu-sw-raster   -- --disable-gpu --disable-software-rasterizer
xrun swiftshader             -- --use-gl=angle --use-angle=swiftshader --enable-unsafe-swiftshader
xrun swiftshader-novulkansurf -- --use-gl=angle --use-angle=swiftshader --enable-unsafe-swiftshader --disable-vulkan-surface
xrun vulkan-nosurface        -- --use-gl=angle --use-angle=vulkan --enable-features=Vulkan --disable-vulkan-surface
IN
env -i PATH=/usr/sbin:/usr/bin:/sbin:/bin HOME=/root BOX_ROOT="$R" BOX_LD="$PWD/out/libboxld.so" BOX_BINDS=/dev:/proc:/sys BOX_CWD=/root \
  timeout 1100 out/libboxld.so /bin/sh /tmp/c.sh
echo "exit $?"
# The same Chromium with boxld's stand-in GPU (BOX_DRM): does it find a render node now, and what does its GPU process say?
sh tools/boxroot/drmtree.sh "$R/tmp/drmtree"
cat > "$R/tmp/d.sh" <<'IN'
export HOME=/root XDG_RUNTIME_DIR=/tmp/rt; mkdir -p /tmp/rt; chmod 700 /tmp/rt
Xvfb :98 -screen 0 800x600x24 -extension GLX >/tmp/xvfb2.log 2>&1 &
sleep 2; export DISPLAY=:98
for v in "x11-gles --ozone-platform=x11 --use-gl=angle --use-angle=gles" "x11-default --ozone-platform=x11" "headless-default --headless=new"; do
  set -- $v; name=$1; shift
  echo "=== BOX_DRM $name: $*"
  timeout 60 chromium --no-sandbox --user-data-dir=/tmp/ud2-$name --enable-logging=stderr --v=0 "$@" 'data:text/html,<body style="background:red">' >/tmp/d.log 2>&1 &
  CP=$!; sleep 15
  echo "alive: $(kill -0 $CP 2>/dev/null && echo yes || echo NO)"
  pkill -f ud2-$name; sleep 1
  grep -aE "FATAL|Check failed|ERROR|MESA|drm|gbm|zink|pdev" /tmp/d.log | grep -av "viz_main_impl\|gpu_process_host\|dbus\|bus.cc\|kwallet\|UPower\|ibus\|gcm" | sed -E 's/^\[[0-9:\/.]+//' | sort | uniq -c | sort -rn | head -10 | cut -c1-230
done
IN
echo "##### with BOX_DRM"
env -i PATH=/usr/sbin:/usr/bin:/sbin:/bin HOME=/root BOX_ROOT="$R" BOX_LD="$PWD/out/libboxld.so" BOX_BINDS=/dev:/proc:/sys BOX_CWD=/root BOX_DRM="$R/tmp/drmtree" \
  timeout 300 out/libboxld.so /bin/sh /tmp/d.sh
echo "##### control: the same without BOX_DRM"
env -i PATH=/usr/sbin:/usr/bin:/sbin:/bin HOME=/root BOX_ROOT="$R" BOX_LD="$PWD/out/libboxld.so" BOX_BINDS=/dev:/proc:/sys BOX_CWD=/root \
  timeout 300 out/libboxld.so /bin/sh /tmp/d.sh
echo "exit $?"
