# Box
Self-contained Linux userland for the Xiaomi Pad 8 (unrooted, proot-based).

## Build the app
Actions -> **build-apk** -> Run workflow -> download artifact `Box.apk` (a plain APK, no unzipping) -> install it.

## Run a rootfs
Pick a preset or paste a URL, tap **Download and install**, then **Run** under step 3.
- Alpine (tiny, musl):   https://dl-cdn.alpinelinux.org/alpine/v3.23/releases/aarch64/alpine-minirootfs-3.23.3-aarch64.tar.gz
- Debian trixie (30 MB, glibc, needed for GPU): https://raw.githubusercontent.com/debuerreotype/docker-debian-artifacts/dist-arm64v8/trixie/slim/oci/blobs/rootfs.tar.gz

## GPU (Adreno 825, Vulkan via Turnip/KGSL) - experimental
1. Actions -> **build-turnip** -> Run workflow. It publishes release `turnip-latest` with a musl and a glibc build.
2. Install a rootfs. The repo is private, so tap **Open download page**, download the matching file in your signed-in browser,
   then tap **Choose downloaded file**:
   - Alpine (works today): `turnip-musl-aarch64.tar.gz`
   - Debian: `turnip-glibc-aarch64.tar.gz`
3. Alpine: `apk add vulkan-loader vulkan-tools libstdc++ zstd-libs expat zlib`
   Debian: `apt-get update && apt-get install -y libzstd1 libexpat1 zlib1g libvulkan1 vulkan-tools`
4. Run `vulkaninfo --summary` (try `TU_DEBUG=sysmem vulkaninfo --summary` if it crashes).

## Roadmap (unrooted constraints)
- [x] Reliable static proot in CI, hard links + DNS in installer
- [ ] GPU: Turnip (KGSL) headless Vulkan -> Zink/OpenGL -> display surface
- [ ] systemd-compatible service supervisor (real systemd as PID 1 needs root)
- Findings on this device: Syscall User Dispatch unsupported (kernel 6.6), no /dev/kvm, /dev/kgsl-3d0 opens,
  proot adds ~no cost to non-path syscalls.
