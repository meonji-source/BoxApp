"""Lets Mesa 25.1.x's EGL run Zink on a Wayland compositor that has no DRM render node.

Android reaches the Adreno through KGSL only, so there is no render node to hand to the compositor.
Mesa already presents Zink through Vulkan's shared-memory path (kopper + wl_shm); it just refuses to start
without a dmabuf/DRM device. With LIBGL_KOPPER_DRI2 set it skips those checks. The idea comes from the same
variable in the Local Desktop project's Mesa patch (written for another Mesa release; this one is ours).
Usage: python3 apply.py /path/to/mesa-source
"""
import sys

path = sys.argv[1] + "/src/egl/drivers/dri2/platform_wayland.c"
s = open(path).read()
ENV = 'getenv("LIBGL_KOPPER_DRI2")'

def swap(old, new):
    global s
    assert s.count(old) == 1, f"expected exactly one match for:\n{old}"
    s = s.replace(old, new)

swap("""      if (!dri2_initialize_wayland_drm_extensions(dri2_dpy) && !disp->Options.ForceSoftware)
         goto cleanup;
""", f"""      if (!dri2_initialize_wayland_drm_extensions(dri2_dpy) && !disp->Options.ForceSoftware &&
          !{ENV})
         goto cleanup;
""")
swap("""      if (!disp->Options.ForceSoftware) {
         loader_get_user_preferred_fd(""", f"""      if (!disp->Options.ForceSoftware && !{ENV}) {{
         loader_get_user_preferred_fd(""")
swap("""   if (!dri2_setup_device(disp, disp->Options.ForceSoftware)) {
      _eglError(EGL_NOT_INITIALIZED, "DRI2: failed to setup EGLDevice");
      goto cleanup;
   }

   dri2_setup_screen(disp);

   dri2_wl_setup_swap_interval(disp);

   dri2_wl_add_configs_for_visuals(disp);

   if (disp->Options.Zink && dri2_dpy->fd_render_gpu >= 0 &&""", f"""   /* Zink without a render node has no device to describe. */
   if ((disp->Options.ForceSoftware || !disp->Options.Zink || !{ENV}) &&
       !dri2_setup_device(disp, disp->Options.ForceSoftware)) {{
      _eglError(EGL_NOT_INITIALIZED, "DRI2: failed to setup EGLDevice");
      goto cleanup;
   }}

   dri2_setup_screen(disp);

   dri2_wl_setup_swap_interval(disp);

   dri2_wl_add_configs_for_visuals(disp);

   if (disp->Options.Zink && dri2_dpy->fd_render_gpu >= 0 &&""")
open(path, "w").write(s)
print("patched", path)
