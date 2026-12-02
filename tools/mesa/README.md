Mesa (OpenGL through Zink) for the Wayland screen.

`0001-egl-wayland-zink-kopper-without-render-node.patch` comes from the Local Desktop project
(GPL-3.0; see its `patches/build-mesa` folder). It lets Mesa's EGL use Zink on a Wayland compositor that has no DRM render node, which is the
situation on Android (the Adreno is reached through KGSL only). Turn it on with `LIBGL_KOPPER_DRI2=1`.
Applied to Mesa 25.1.9, the version Alpine 3.22 ships.
