# Box
Self-contained Linux userland for the Xiaomi Pad 8 (unrooted).

## Build
1. Actions tab -> build-apk -> Run workflow. (Two jobs: `proot` builds on an arm64 runner, `build` makes the APK.)
2. Download artifact `Box-apk`, install `app-debug.apk` on the Pad.
3. In the app: Probe -> paste an arm64 rootfs .tar.gz/.tar.xz URL -> Install -> Run.
   Examples: Alpine minirootfs aarch64, Debian/Ubuntu arm64 rootfs.

## Roadmap (unrooted constraints)
- [x] Reliable static proot in CI, hard links + DNS handled in installer
- [ ] GPU: Mesa Turnip (KGSL backend) + Zink via /dev/kgsl-3d0
- [ ] systemd-compatible service supervisor (real systemd as PID 1 needs root)
- [ ] Lower-overhead syscall interposer via Syscall User Dispatch (needs probe results)
