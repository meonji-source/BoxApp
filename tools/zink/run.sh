#!/bin/sh
# Runs an OpenGL Wayland client (weston-simple-egl) through Zink inside Alpine 3.22, against the
# compositor socket given by WAYLAND_DISPLAY / XDG_RUNTIME_DIR. Used by the headless example in CI,
# with lavapipe standing in for the Adreno (no DRM render node, like on the tablet).
set -eu
exec docker run --rm -v "$XDG_RUNTIME_DIR:$XDG_RUNTIME_DIR" \
  -e XDG_RUNTIME_DIR -e WAYLAND_DISPLAY \
  -e MESA_LOADER_DRIVER_OVERRIDE=zink -e MESA_VK_WSI_DEBUG=sw -e "ZINK_DEBUG=${ZINK_DEBUG:-}" \
  -e EGL_LOG_LEVEL=debug -e MESA_DEBUG=1 -e LIBGL_DEBUG=verbose \
  "${ZINK_IMAGE:-box-zink-test}" "$@"
