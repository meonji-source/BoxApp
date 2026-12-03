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

## Run a system
Tap a preset or paste a URL, tap **Download and install**, then **Run** under step 3.
- Alpine 3.22 (tiny, musl; tested): https://dl-cdn.alpinelinux.org/alpine/v3.22/releases/aarch64/alpine-minirootfs-3.22.2-aarch64.tar.gz
- Debian trixie (glibc; untested here): https://raw.githubusercontent.com/debuerreotype/docker-debian-artifacts/dist-arm64v8/trixie/slim/oci/blobs/rootfs.tar.gz

A new system replaces the old one only after it unpacks completely.

## GPU (experimental)
1. Actions -> **build-turnip** -> Run workflow. It publishes release `turnip-latest` with a musl and a glibc build.
2. Install a system. The repo is private, so the app cannot download from the release by URL. Tap **Open download page**,
   download the matching file in a signed-in browser, then tap **Choose downloaded file**:
   - Alpine: `turnip-musl-aarch64.tar.gz`
   - Debian: `turnip-glibc-aarch64.tar.gz`
3. Tap **GPU packages**, then **Run**. The commands are:
   - Alpine: `apk add vulkan-loader vulkan-tools libstdc++ zstd-libs expat zlib spirv-tools mesa-egl mesa-gles mesa-dri-gallium`
   - Debian: `apt-get update && apt-get install -y libzstd1 libexpat1 zlib1g libvulkan1 vulkan-tools`
4. Tap **GPU check**, then **Run** (`vulkaninfo --summary`; try `TU_DEBUG=sysmem vulkaninfo --summary` if it crashes).
   Warnings about `DISPLAY` and `XDG_RUNTIME_DIR` are expected, as there is no display yet.
5. Tap **Test the GPU** (Alpine only). It runs a Vulkan compute job and an off-screen OpenGL ES draw through Zink,
   checks the results, and prints `PASS` or `FAIL` for each. Sources are in `tests/gpu`; CI runs them on a
   software GPU, which shows the tests work but says nothing about the Adreno.

The musl driver is built on Alpine edge but runs on 3.22, so a later driver build could stop loading there.

## Wayland screen (experimental)
Step 1 of showing Linux apps on screen. The compositor is in `wayland/` (Rust, Smithay).
1. Install Alpine, then tap **Install demo programs** under step 4.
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
