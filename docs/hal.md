# Box HAL: where to look when something breaks

Box runs a Linux guest on Android. Three places decide what the guest (and the compositor) is told about the hardware. Each has one table or one
interface, and one log, so a wrong answer can be found by reading, not by bisecting.

## 1. What a guest program is told about the GPU

| Piece | File | Job |
|---|---|---|
| Rule table | `tools/hal/box_hal.h` (`hal_table`) | consumer x question -> answer. The only place a rule lives. |
| boxld | `tools/boxroot/boxld.c` | syscall layer; asks the table for the stand-in fd's device number |
| boxgbm | `tools/boxgbm/boxgbm.c` | preloaded libdrm/EGL shims; ask the table for `drmGetDevice2`, the EGL extension string and `stat` |

Consumers (by executable name): `default`, `kwin` (`kwin*`), `chromium` (`chrom*`). Questions: `fd_rdev`, `fake_dev`, `egl_ext`, `node_stat`; the
header comment says what each value means, and why each non-default cell exists.

**See what a program was told:** `cat /tmp/box-hal.log` or `box-hal show`. One line per process and question:
`pid 6424 kwin  egl_ext -> drm  [table]`. `[BOX_HAL override]` means someone changed the cell for that run.

**Change a rule for one run, no rebuild:** `BOX_HAL="chromium.fd_rdev=226:128,kwin.egl_ext=real" chromium --no-sandbox`
(`*` = every consumer; later items win; malformed items are ignored).

**Change a rule for a program you don't start yourself** (KWin starts with the session): put the same line in the guest file `/etc/box-hal`, e.g. `echo 'kwin.fd_rdev=0:0' > /etc/box-hal`, and restart the session. `BOX_HAL` in a program's environment wins over the file.

**Change a rule for good:** edit the cell in `box_hal.h`, then `sh tests/hal/run.sh --update` and review the `expected.txt` diff. CI job
`hal-matrix` fails naming the cell if the table and `expected.txt` disagree (and if the hosted and freestanding builds disagree).

### Devices inside boxld
`struct hal_dev` (boxld.c) is one stand-in device: DRM render node and fbdev are two rows in `hal_register()`. The syscall switcher loops over the
registered devices; nothing in it names a device. The ioctl trap mask is computed from the device type bytes (`hal_ioctl_filter`). A new device =
a new set of functions plus one row.

## 2. What the compositor needs from the platform

`wayland/src/platform/mod.rs` is the line. The compositor never names Android; it needs only:

| Interface | Android adapter | Headless adapter |
|---|---|---|
| `Presenter` (where frames go) | Surface via OpenGL ES, else CPU | memory (`headless::Sink`) |
| `BufferBackend` (window buffers shared as dma-bufs) | AHardwareBuffer (`platform/android/buffers.rs`) | none (`NoBuffers`) |
| `InputEvent` (what the user does) | JNI calls from the UI thread | `Running::send` |

`runtime::start` runs the loop for any presenter. Nothing outside `platform/android` may use `jni`, `ANativeWindow` or `AHardwareBuffer`.
CI runs the real loop on the headless adapter (`cargo run --example replay`) with replayed input; no device needed.

## 3. The Kotlin side

`app/src/main/java/dev/box/NativeBridge.kt` holds every JNI native for the compositor; the Rust symbols are `Java_dev_box_NativeBridge_*`.
Add a native in both places and in the `JNI exports` check in `.github/workflows/build.yml`.

## One GPU identity (the Vulkan layer)

Turnip on KGSL has no DRM device, so Vulkan reports no render-node number and Zink/ANGLE/KWin cannot match the GPU to the node they were given.
`tools/boxvk` is an implicit Vulkan layer (`VK_LAYER_BOX_drm`, installed by the app as `/usr/share/vulkan/implicit_layer.d/box_drm.json` +
`/nb/libboxvk.so`) that adds `VK_EXT_physical_device_drm` with render node 226:128, the same number boxld shows for the stand-in node. With it,
every program gets the same answers (table cells marked `auto`), no fake `drmGetDevice2` device, and boxld puts `libboxgbm.so` in every program's
`LD_PRELOAD` (`inject` cell).

Roll back: `touch /root/.box-no-vkdrm` and restart the session (the layer is not installed, `auto` falls back to the old per-program answers), or
`BOX_NO_VKDRM=1` for one program, or `echo '*.inject=off' > /etc/box-hal` to stop the preload injection.
