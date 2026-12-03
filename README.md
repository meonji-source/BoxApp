# Box
Self-contained Linux userland for the Xiaomi Pad 8, unrooted and proot-based.

## Goals
1. A Linux system inside one Android app, with no root.
2. GPU acceleration on the Adreno 825: Vulkan through Turnip (KGSL), then OpenGL through Zink, then output on screen.
3. A systemd-compatible service supervisor (real systemd as PID 1 needs root).

## Current state (2026-12-01)
Checked on the device (kernel 6.6.118, Android 15 base):
- [x] Alpine 3.22 installs, runs commands and installs packages with `apk`
- [x] GPU driver add-on installs from a downloaded file
- [x] Turnip detects the Adreno 825 (Vulkan 1.4.363, Mesa 26.3.0-devel)
- [x] Vulkan compute on the Adreno: 1,048,576 values computed and verified
- [x] OpenGL ES 3.2 through Zink (Alpine Mesa 25.1.9): off-screen triangle drawn and read back

Not done or not tested:
- [ ] Real workloads and performance (the tests below are small correctness checks)
- [ ] Desktop OpenGL through Zink (only OpenGL ES has been tested)
- [ ] Display surface
- [x] Service supervisor (`boxd`: reads systemd unit files, provides `systemctl` and `journalctl`, runs as an Android foreground service; see boxd/README.md)
- [ ] Debian trixie and the glibc driver on the device

## Build and install the app
Actions -> **build-apk** -> Run workflow -> download artifact `Box.apk` (a plain APK, no unzipping) -> install it.

Builds are signed with the key in `app/box-debug.keystore`, so a newer APK installs over the old one and keeps
the installed system. An app signed with any other key (builds made before this file existed) must be uninstalled
first, which erases the installed system. Anyone with this repo can sign with that key: replace it and keep it
private before publishing the app or the repo.

## Set up and use
Open **Home**. It lists four components, each marked *Installed*, *Ready* or *Not installed*:
- **System** (Alpine 3.22) and **Desktop** (labwc, foot, fonts)
- **Turnip** (Vulkan on the Adreno 825) and **Zink** (OpenGL on top of Vulkan)

Tap **Install everything**. It installs whatever is missing, in order: the system (the only download), the desktop,
then both GPU drivers. The drivers are bundled in the APK (CI downloads them from the `turnip-latest` release when it
builds), so there is no browser step. When the desktop is installed, **Start desktop** plays a short animation (a cube tumbles around the outline of a bigger cube, the faces fill in with little cubes, the Box turns a face to the screen and it zooms into the desktop)
(skipped when the system animation scale is off, or tap to skip) and opens the desktop.

**Update a driver:** tap its card. The page shows what is installed (version and source: bundled, file or link),
the bundled copy for comparison, and these ways to update it: **Downloaded file**, **Link** to an archive, or the
**Download page** (the repo is private, so the app cannot fetch the release itself). **Reinstall bundled** goes back
to the shipped copy. Turnip and Zink update separately.

**Tools** has the command runner, the demos (Terminal, Vulkan cube, OpenGL triangle, Moving shapes, Flower, Input
test), **Test the GPU**, diagnostics, and under **Advanced** another system (Debian is untested) or your own image URL.

A new system replaces the old one only after it unpacks completely, and it removes the desktop and drivers with it;
run **Install everything** again afterwards.

## GPU drivers (experimental)
1. Actions -> **build-turnip** -> Run workflow. It publishes release `turnip-latest` with Turnip (musl and glibc) and
   Zink (`mesa-zink-musl-aarch64.tar.gz`).
2. Actions -> **build-apk** bundles the musl Turnip and the Zink archive into the APK. Without that release the APK
   still builds, with no bundled drivers.
3. On the device, Home installs them. Both need Alpine; the libraries they use come from `apk`.
4. **Tools -> Test the GPU** runs a Vulkan compute job and an off-screen OpenGL ES draw through Zink, checks the
   results, and prints `PASS` or `FAIL` for each. Sources are in `tests/gpu`; CI runs them on a software GPU, which
   shows the tests work but says nothing about the Adreno.

The musl driver is built on Alpine edge but runs on 3.22, so a later driver build could stop loading there.
Space Grotesk (the app font, SIL OFL) is in `app/src/main/res/font`; its licence is in `licenses/`.

## Wayland screen (experimental)
Step 1 of showing Linux apps on screen. The compositor is in `wayland/` (Rust, Smithay).
1. Tap **Install everything** on Home.
2. Tap **Moving shapes** or **Flower**. Press Back to close. **Input test** opens `weston-eventdemo`, which prints the events it receives at the bottom;
the line at the top shows what Android delivered.

**Flower** also needs `xkeyboard-config`, which **Install demo programs** includes. Box builds its own proot (`tools/proot`) because the stock arm64 build cannot check guest paths with `faccessat2`, which libxkbcommon uses.

**Mouse and keyboard:** a Bluetooth or USB mouse and keyboard control the program (pointer, left/middle/right
buttons, wheel, all keys with Shift/Ctrl/Alt). A finger acts as a left-click. Back, Home, volume and power keys stay
with Android. On-screen keyboard text and real multi-touch are not done yet.

Works only with software-drawn (`wl_shm`) windows, at half the screen resolution, with the orientation locked.
Leaving the screen stops the program. There is no popup menu, on-screen keyboard text or GPU support yet.

Plan:
- [x] 1. A software-drawn window on screen (**Moving shapes** and **Flower** both work on the Xiaomi Pad 8)
- [x] 2a. Mouse and keyboard (work on the Xiaomi Pad 8 with its keyboard case and a Bluetooth mouse)
- [ ] 2b. Touch gestures and the on-screen keyboard
- [x] 3. Turnip built with Wayland support, GPU-drawn windows. Vulkan (`vkcube`) and OpenGL through Zink (`weston-simple-egl`) both work on the device. The compositor draws with OpenGL ES at the screen's full resolution (output scale 2, CPU fallback if OpenGL fails). Client frames still arrive through shared memory, not zero-copy. OpenGL needs the `mesa-zink-musl-aarch64.tar.gz` add-on (our Mesa 25.1.9 with a small EGL patch, see `tools/mesa/`) added in step 2.
- [x] 4. A lightweight desktop session (labwc with a foot terminal, run as one full-screen window; drawn in software, so expect it to be slower than the GPU demos. Works with an external mouse and keyboard; touch is step 2b)

The plan allows adapting code from [Local Desktop](https://github.com/localdesktop/localdesktop) (GPL-3.0). None has
been copied so far. Once any is, anything distributed must be under the GPL.

## Known issues
- **Alpine 3.23:** `apk` fails with `Operation not permitted`. Its apk 3 saves files with `O_TMPFILE` + `linkat`, which
  fails under upstream proot 5.4.0 `--link2symlink` (reproduced on a PC). A trial build of Termux's proot compiled
  but could not run programs on the CI runner, so it was reverted.
- No keyboard input to commands (they receive end-of-file) and no cancel button.
- A failed add-on install can leave it partly unpacked.
- Add-on files whose path crosses an absolute symlink in the system are skipped.
- If one driver variant fails to build, publishing removes its previous copy from the release.

## Findings on this device
- Syscall User Dispatch is unsupported, there is no `/dev/kvm`, and `/dev/kgsl-3d0` opens.
- System calls without a path run at about native speed under proot.
- Path calls are much slower (one run, verbose logging on): `stat` 156.5 us vs 5.5 us native,
  `open`+`close` 114 us vs 8.3 us.
