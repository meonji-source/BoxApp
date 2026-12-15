<p align="center"><img src="docs/icon.svg" width="120" alt="Box"></p>

# Box
Self-contained Linux userland for the Xiaomi Pad 8, unrooted. It runs Alpine through `boxld`, Box's own in-process loader (proot is kept as a fallback).

## Goals
1. A Linux system inside one Android app, with no root.
2. GPU acceleration on the Adreno 825: Vulkan through Turnip (KGSL), then OpenGL through Zink, then output on screen.
3. A systemd-compatible service supervisor (real systemd as PID 1 needs root).

## Current state (2026-12-15)
Checked on the device (kernel 6.6.118, Android 15 base):
- [x] Alpine 3.22 installs, runs commands and installs packages with `apk`
- [x] GPU driver add-on installs from a downloaded file
- [x] Turnip detects the Adreno 825 (Vulkan 1.4.363, Mesa 26.3.0-devel)
- [x] Vulkan compute on the Adreno: 1,048,576 values computed and verified
- [x] OpenGL ES 3.2 through Zink (Alpine Mesa 25.1.9): off-screen triangle drawn and read back

Not done or not tested:
- [ ] Real workloads and performance (the tests below are small correctness checks)
- [ ] Desktop OpenGL through Zink (only OpenGL ES has been tested)
- [x] Display surface: Box's own Wayland compositor (Smithay), with KDE Plasma running nested on it (KWin and Plasma drawn by the GPU through Zink and Turnip)
- [x] `boxld` replaces proot: path translation in the process itself with seccomp, no ptrace tracer, so the Plasma stalls of 2.5 to 3 seconds are gone (`stat` about 10 us, was 156 us)
- [x] Desktop apps: foot, Konsole, Dolphin and Firefox start; Firefox's GPU probe now reports the Adreno 825 (WebRender and accelerated canvas on)
- [x] Zero-copy frames: clients export their frames as dma-bufs from Android hardware buffers (box-buffers-v1); the compositor samples them as EGL textures, no pixel is copied, and hardware buffers are pooled and reused instead of allocated fresh per frame
- [x] Leaked hardware buffers are reclaimed: a client that holds buffers it never shows and never destroys costs memory Box cannot reuse; after 30 s they are destroyed server side (`BOX_WL_NO_EVICT` disables this)
- [x] `boxld` presents a DRM device (0:0, 1920x1080@60, atomic with syncobjs, dumb buffers and prime fds through memfds), so guests that require a DRM node run
- [x] The desktop survives MIUI's freezer: a foreground service keeps the app in the foreground oom-adj class, so the system stops suspending (which looked like a hung desktop) and killing it
- [x] FPS overlay: a frame-rate counter in the top-left corner of the desktop, switched in System Diagnostics > Graphics
- [x] Service supervisor (`boxd`: reads systemd unit files, provides `systemctl` and `journalctl`, runs as an Android foreground service; see boxd/README.md)
- [ ] Debian trixie and the glibc driver on the device
- [x] Sound: Box's own ALSA device (`libboxalsa`, `tools/boxalsa`) writes into the app's AudioTrack; Firefox video and audio stay in step
- [x] Mouse: the app captures the Android mouse, so KWin owns the pointer (no Android cursor, no edge gestures); KWin's own cursor is drawn by Box, by name from the Breeze theme (cursor-shape) or from KWin's picture; pointer lock (games) and relative motion are supported
- [x] Screen: the refresh rate follows the panel (144 Hz here): Box answers `wp_presentation`, which KWin 6.3+ uses to learn the rate; resolution and refresh rate can be changed while running (Display (Box) in the launcher)
- [x] KDE apps: System Settings, Dolphin, Konsole, Kate and more are installed with the desktop
- [ ] Firefox: hardware video decoding (no VA-API) is off, and widget frames used to be copied through wl_shm (fullscreen WebGL about 27 fps) because GfxInfo blocklists DMABUF surface export on every Mesa driver as a "broken driver"; the launcher now spoofs the GL version to one without the word "Mesa" (`MOZ_GFX_SPOOF_GL_VERSION`), so the blocklist misses and frames are exported as dma-bufs (zero-copy since the box-buffers work)
- [ ] vel.gg/bsz (Kino der Toten) loads but stays at the intro: the game's own asset gate takes minutes and the pointer lock has not been confirmed to reach the game
- [ ] KDE's own Display page shows one fixed resolution (a nested KWin has a single mode); choosing one needs the Display (Box) tool or a patched KWin
- [x] Touch: fingers and the pen tip are real touch points (`wl_touch`): taps, swipe-scrolling and pinch-to-zoom work in apps. Dragging a window by its title bar worked after a session restart but not always before one; this needs more testing
- [ ] On-screen keyboard
- [ ] Ending all guest processes when the app exits (proot's `--kill-on-exit` has no equivalent yet)

## Build and install the app
Actions -> **build-apk** -> Run workflow -> download artifact `Box.apk` (a plain APK, no unzipping) -> install it.

Builds are signed with the key in `app/box-debug.keystore`, so a newer APK installs over the old one and keeps
the installed system. An app signed with any other key (builds made before this file existed) must be uninstalled
first, which erases the installed system. Anyone with this repo can sign with that key: replace it and keep it
private before publishing the app or the repo.

## Set up and use
Box starts like a PC. A normal launch plays the start-up screen (a cube tumbles around the outline of a bigger cube,
the faces fill in with little cubes, the Box turns a face to the screen) with a short report of the device and the
installed pieces, then **boots the desktop**. Tap to skip the animation. Back from the desktop closes Box.

**Setup** is a BIOS-style configuration screen. It opens only when you ask for it: press **F2** or hold **both volume
keys** during the start-up screen. If nothing can boot yet (no system, or no desktop) Setup opens by itself. Leaving
Setup (**F10**, Esc, or the Exit tab) boots the desktop right away. Setup has nothing to save: installs and driver
updates apply as you make them.

Tabs (arrow keys or touch; the tab block and rows animate on a change, unless the system animation scale is off):
- **Install** (only without a system): Alpine 3.22 (download), an image file or an image link. It then installs the
  desktop and both GPU drivers.
- **Account** (on Install, and on Components for an installed system): hostname, username, password, timezone and
  keyboard layout. A fresh install applies them in its own step: hostname and `/etc/hosts`, the timezone (installs
  `tzdata` if it is not UTC), a user in the `wheel`, `video`, `audio` and `input` groups, and the password through
  `chpasswd` (typed once, handed over in a private file that is deleted, never stored or logged; with no username it
  sets root's). The keyboard layout is passed to the desktop if the installed system has it. With no username the
  system stays root only, as before.
- **System Info**: model, SoC, Android, kernel, CPU cores, memory, storage, display, GPU, Box version, installed
  components, supervisor state. **Copy report** puts it on the clipboard for bug reports.
- **Components**: System, Desktop, Turnip (Vulkan) and Zink (OpenGL), each *Installed*, *Ready* or *Not installed*
  with version and source. **F9 Install everything** installs whatever is missing, in order (the system is the only
  download). The drivers are bundled in the APK (CI downloads them from the `turnip-latest` release when it builds).
  Open a driver for **Reinstall bundled copy**, **Update from file**, **Update from link** or **Open download page**;
  Turnip and Zink update separately.
- **Tools**: quick commands (System info, GPU check, Test the GPU) that run in the Terminal tab, Run on screen,
  the demos, Diagnostics, and Advanced (another system: Debian is untested, a link, or a file).
- **Terminal**: a real interactive shell inside the system on a pseudo-terminal (colours, vim, htop, Ctrl+C, window
  resize, scrollback). On-screen keys for Esc, Tab, Ctrl, arrows, `|`, `/`, `~`, `-`, Paste and Copy. Alt+Left and
  Alt+Right switch tab. Shift+PageUp/PageDown scroll back; dragging scrolls too.
- **Services**: the `boxd` supervisor and its units.
- **Exit**: Exit and start desktop, Close Box, Install everything.

A new system replaces the old one only after it unpacks completely, and it removes the desktop and drivers with it;
Install everything puts them back.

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
VT323 (the app font, SIL OFL) is in `app/src/main/res/font`; its licence is in `licenses/`.

## Wayland screen (experimental)
Step 1 of showing Linux apps on screen. The compositor is in `wayland/` (Rust, Smithay).
1. Tap **Install everything** on Home.
2. Tap **Moving shapes** or **Flower**. Press Back to close. **Input test** opens `weston-eventdemo`, which prints the events it receives at the bottom;
the line at the top shows what Android delivered.

**Flower** also needs `xkeyboard-config`, which **Install demo programs** includes. Box builds its own proot (`tools/proot`) because the stock arm64 build cannot check guest paths with `faccessat2`, which libxkbcommon uses.

**Mouse and keyboard:** a Bluetooth or USB mouse and keyboard control the program (pointer, left/middle/right
buttons, wheel, all keys with Shift/Ctrl/Alt). Fingers and the pen tip are sent as real touch points. Back, Home, volume and power keys stay
with Android. On-screen keyboard text is not done yet.

Works with software-drawn (`wl_shm`) and GPU-drawn windows, at the screen's full resolution (output scale 2), with
the orientation locked. Leaving the screen stops the program. There is no popup menu or on-screen keyboard text yet.

Plan:
- [x] 1. A software-drawn window on screen (**Moving shapes** and **Flower** both work on the Xiaomi Pad 8)
- [x] 2a. Mouse and keyboard (work on the Xiaomi Pad 8 with its keyboard case and a Bluetooth mouse)
- [x] 2b. Touch: real touch points, with taps, scrolling and pinch-to-zoom (dragging a window by its title bar needs more testing)
- [ ] 2c. The on-screen keyboard
- [x] 3. Turnip built with Wayland support, GPU-drawn windows. Vulkan (`vkcube`) and OpenGL through Zink (`weston-simple-egl`) both work on the device. The compositor draws with OpenGL ES at the screen's full resolution (output scale 2, CPU fallback if OpenGL fails). Client frames arrive zero-copy: clients export Android hardware buffers as dma-bufs (box-buffers-v1), which the compositor samples as EGL textures. OpenGL needs the `mesa-zink-musl-aarch64.tar.gz` add-on (our Mesa 25.1.9 with a small EGL patch, see `tools/mesa/`) added in step 2.
- [x] 4. A lightweight desktop session (labwc with a foot terminal, run as one full-screen window; drawn in software, so expect it to be slower than the GPU demos. Works with an external mouse and keyboard; touch is step 2b, done)

The plan allows adapting code from [Local Desktop](https://github.com/localdesktop/localdesktop) (GPL-3.0). None has
been copied so far. Once any is, anything distributed must be under the GPL.

## boxld, the proot replacement
`boxld` (`tools/boxroot/boxld.c`) is a static arm64 program that loads each guest program itself and installs a seccomp
filter. Calls that take a path are trapped with `SECCOMP_RET_TRAP`; a `SIGSYS` handler rewrites the path into the guest
root (using `openat2` with `RESOLVE_IN_ROOT`) and repeats the call. `execve` runs the next program through `boxld` again.
It also fakes root (`getuid` and friends return 0, `chown` does nothing). Things it does on purpose:
- hot calls (`ppoll`, `epoll_pwait`) are not trapped, because that brought the lag back; `rt_sigprocmask` is, so `SIGSYS` is never blocked
- programs that install their own seccomp filter (Firefox's sandbox) have it accepted and dropped, since it would kill the loader's own calls
- `/proc/bus/pci/devices` reads as empty: Android denies it, and libpci then exits, which made Firefox block every GPU feature
- `O_TMPFILE` answers `EOPNOTSUPP`, as under proot

Switch back to proot by creating `files/use-proot` in the app's data folder. Tracing: create `files/box-trace`; the guest then writes `/tmp/boxld-trace.txt`.

## Display, mouse and sound
- **Display (Box)** (application launcher, or `box-display`): lists resolutions (the panel's size and fractions of it) and the panel's refresh rates, then applies the choice within a second. The app resizes its drawing surface (Android scales it to the panel), asks Android for the display mode, and tells the compositor, which updates the output mode and resizes full-screen windows. The Ctrl+Alt+D key shows or hides the debug overlay (hidden by default, so no Android view covers the desktop).
- **Frame rate report:** every 5 seconds `/tmp/box-wayland/box-wl.log` gets a `frames:` line (commits, frame callbacks, draws, draw and swap time) and a `stats:` line (open fds, live hardware buffers, resident memory). It shows which stage limits the frame rate.
- **FPS overlay:** a frame-rate counter in the top-left corner of the desktop, switched in System Diagnostics > Graphics.
- **Logs:** `/tmp/box-wayland/box-wl.log` (compositor), `/tmp/kwin.log`, `/tmp/plasma.log`. The compositor log is also mirrored to `/sdcard/Box/output/box-wl.log` and logcat (tag `boxwl`), so it can be read from outside the app.
- **Cursor shapes:** if KWin asks by name, `cursor shape NAME` lines in the compositor log say whether the theme had it.

## Known issues
- **KDE cache:** KSvg keeps its element cache in a file `~/.cache/ksvg-elements`; a directory of that name makes every lookup fail. `start-kde` removes such a directory.
- **`unzip` install:** `apk add unzip` fails creating `usr/bin/zipinfo` ("Permission denied"); the other packages still install.
- **Firefox crash can still end the desktop:** KWin can crash copying a client's shared-memory frame (seen with Firefox video). `libboxgbm` skips that one copy instead of dying; it is not confirmed fixed.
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
- Under `boxld` a `stat` takes about 10 us and a `fork` plus `exec` about 6 ms (100,000 `stat` calls in 1 s).
- Path calls are much slower (one run, verbose logging on): `stat` 156.5 us vs 5.5 us native,
  `open`+`close` 114 us vs 8.3 us.
