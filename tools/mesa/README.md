Mesa (OpenGL through Zink) for the Wayland screen, built by the `mesa` job of `build-turnip.yml`.

`apply.py` makes Mesa 25.1.9's EGL (the version Alpine 3.22 ships) start Zink on a Wayland compositor
that has no DRM render node, which is the situation on Android (the Adreno is reached through KGSL only).
Turn it on with `LIBGL_KOPPER_DRI2=1`. The variable name and idea follow the Local Desktop project
(GPL-3.0), whose own patch targets a different Mesa release; this script is written for 25.1.
