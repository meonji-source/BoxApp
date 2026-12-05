<p align="center"><img src="docs/icon.svg" width="120" alt="Box"></p>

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
buttons, wheel, all keys with Shift/Ctrl/Alt). A finger acts as a left-click. Back, Home, volume and power keys stay
with Android. On-screen keyboard text and real multi-touch are not done yet.

**Games and shortcuts:** press **Ctrl+Alt+G** on the Wayland screen to capture the mouse. Android then hides its own pointer and
sends movement instead of positions, and the compositor passes it on as relative motion (`zwp_relative_pointer_v1`), which is what
games and remote desktops need. Press Ctrl+Alt+G again to release it (not Esc, which the desktop uses). The compositor also
implements pointer lock and confinement (`zwp_pointer_constraints_v1`) for clients that talk to it directly; a lock taken by a program
running inside labwc is not passed on by labwc, which is why capture is a switch you flip yourself. Android keeps **Alt+Tab** and the
**Windows key** for itself unless an accessibility service takes them first: turn on **Box key capture** (Tools > Keyboard capture opens
the settings; on a side-loaded app you may first need App info > Allow restricted settings). The service only acts while the Wayland
screen has the focus, and it does not read the screen. Android's own mouse pointer is hidden over the Wayland screen, so only the desktop's cursor shows.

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
