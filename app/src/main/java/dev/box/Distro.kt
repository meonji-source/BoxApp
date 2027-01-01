package dev.box

import java.io.File

/**
 * The Linux systems Box can install and drive. Alpine (musl, apk) was the first; Ubuntu (glibc, apt) is the second.
 * What differs between them lives here: where the image comes from, how packages are installed, what they are called,
 * and which build of the GPU drivers fits (a musl library cannot load into a glibc program or the other way round).
 */
enum class Distro(val key: String, val title: String, val url: String, val glibc: Boolean) {
    ALPINE("alpine", "Alpine Linux 3.22", "https://dl-cdn.alpinelinux.org/alpine/v3.22/releases/aarch64/alpine-minirootfs-3.22.2-aarch64.tar.gz", false),
    // The rolling "daily/current" image of the release: it never goes 404 when a point release replaces a snapshot.
    UBUNTU("ubuntu", "Ubuntu 26.04", "https://cdimage.ubuntu.com/ubuntu-base/resolute/daily/current/resolute-base-arm64.tar.gz", true);

    companion object {
        /** Which system is unpacked in [root], or null for one Box has no support for (the package-based steps skip then). */
        fun of(root: File): Distro? {
            if (File(root, "etc/alpine-release").exists()) return ALPINE
            val id = runCatching {
                File(root, "etc/os-release").readLines().firstOrNull { it.startsWith("ID=") }?.substringAfter('=')?.trim('"')
            }.getOrNull()
            return if (id == "ubuntu" || id == "debian") UBUNTU else null
        }
    }
}

/** Package installation inside the guest, per system. Every function returns a shell command for [Guest.process]. */
object Pkgs {
    /** Alpine mirrors answer "temporary error" now and then; refresh the index and retry a few times. */
    fun apkAdd(pkgs: String) =
        // fc-cache cannot write its cache here; apk records the failed trigger and then ends every later run
        // with "1 error" (exit 1). So: stub fc-cache, and count the
        // job as done when every requested package is installed (the leftover error is only that trigger).
        "have() { m=; for p in $pkgs; do apk info -e \$p >/dev/null 2>&1 || m=1; done; [ -z \"\$m\" ]; }; " +
        "for i in 1 2 3 4 5; do " +
        "if [ -f /usr/bin/fc-cache ] && ! grep -q BOX_STUB /usr/bin/fc-cache; then printf '#!/bin/sh\\n# BOX_STUB\\nexit 0\\n' > /usr/bin/fc-cache; chmod 755 /usr/bin/fc-cache; fi; " +
        "apk update >/dev/null 2>&1; apk add $pkgs && exit 0; " +
        "if have; then echo 'packages installed (ignoring the font-cache trigger error)'; exit 0; fi; " +
        "echo \"apk failed, retry \$i/5\"; sleep 3; done; exit 1"

    /**
     * Debian-family guest. There is no init system here, so the maintainer scripts must not try to start services (policy-rc.d),
     * and fc-cache is stubbed like on Alpine because its cache directory is not writable while installing.
     */
    private const val APT_PRELUDE =
        "export DEBIAN_FRONTEND=noninteractive LC_ALL=C.UTF-8; " +
        "mkdir -p /usr/sbin; printf '#!/bin/sh\\nexit 101\\n' > /usr/sbin/policy-rc.d; chmod 755 /usr/sbin/policy-rc.d; " +
        "printf 'Dpkg::Options { \"--force-unsafe-io\"; \"--force-confdef\"; \"--force-confold\"; };\\nAPT::Install-Recommends \"false\";\\n' > /etc/apt/apt.conf.d/99box; "

    fun aptAdd(pkgs: String) = APT_PRELUDE +
        "for i in 1 2 3 4 5; do " +
        "apt-get update -qq >/dev/null 2>&1; apt-get install -y $pkgs && exit 0; " +
        "echo \"apt failed, retry \$i/5\"; sleep 3; dpkg --configure -a >/dev/null 2>&1; done; " +
        "for s in /var/lib/dpkg/info/*.postinst; do n=\${s##*/}; n=\${n%.postinst}; dpkg -s \$n 2>/dev/null | grep -q \"^Status: install ok unpacked\\|half-configured\" || continue; echo \"== \$n\"; sh -x \$s configure 2>&1 | tail -14; done; exit 1"

    /** One package at a time, so a name this release lacks is skipped, not fatal. */
    private fun addEach(d: Distro, pkgs: String) = when (d) {
        Distro.ALPINE ->
            "if [ -f /usr/bin/fc-cache ] && ! grep -q BOX_STUB /usr/bin/fc-cache; then printf '#!/bin/sh\\n# BOX_STUB\\nexit 0\\n' > /usr/bin/fc-cache; chmod 755 /usr/bin/fc-cache; fi; " +
            "apk update >/dev/null 2>&1; for p in $pkgs; do apk info -e \$p >/dev/null 2>&1 || apk add \$p >/dev/null 2>&1 || apk info -e \$p >/dev/null 2>&1 || echo \"skipped \$p\"; done; true"
        Distro.UBUNTU -> APT_PRELUDE +
            "apt-get update -qq >/dev/null 2>&1; for p in $pkgs; do dpkg -s \$p >/dev/null 2>&1 || apt-get install -y \$p >/dev/null 2>&1 || dpkg -s \$p >/dev/null 2>&1 || echo \"skipped \$p\"; done; true"
    }

    fun add(d: Distro, pkgs: String) = if (d == Distro.ALPINE) apkAdd(pkgs) else aptAdd(pkgs)

    /** The minimal desktop: the labwc compositor and a terminal. */
    fun desktop(d: Distro) = when (d) {
        Distro.ALPINE -> apkAdd("labwc foot xkeyboard-config font-dejavu weston-clients coreutils")
        Distro.UBUNTU -> aptAdd("ca-certificates labwc foot xkb-data fonts-dejavu-core weston")
    }

    /** KDE Plasma 6. Big (well over a gigabyte), and drawn in software. */
    fun kde(d: Distro) = when (d) {
        Distro.ALPINE -> apkAdd("kwin plasma-workspace plasma-desktop plasma-workspace-wallpapers breeze breeze-icons dbus wl-clipboard xclip foot font-dejavu xkeyboard-config coreutils")
        Distro.UBUNTU -> aptAdd("kwin-wayland plasma-workspace plasma-desktop plasma-workspace-wallpapers breeze breeze-icon-theme dbus dbus-x11 wl-clipboard xclip foot fonts-dejavu-core xkb-data")
    }

    /** The everyday KDE programs: System Settings, files, terminal, editor, and so on. */
    fun kdeApps(d: Distro) = when (d) {
        Distro.ALPINE -> addEach(d, "systemsettings kscreen dolphin konsole kate kdialog kinfocenter plasma-systemmonitor ark gwenview spectacle kcalc xwayland xkbcomp xdpyinfo xeyes plymouth plymouth-themes")
        Distro.UBUNTU -> addEach(d, "systemsettings kscreen dolphin konsole kate kdialog kinfocenter plasma-systemmonitor ark gwenview spectacle kcalc xwayland x11-xkb-utils x11-utils x11-apps plymouth plymouth-theme-spinner")
    }

    /** What both GPU drivers need around them (their own libraries come from the driver archives). */
    fun driverLibs(d: Distro) = when (d) {
        Distro.ALPINE -> apkAdd(DriverStore.ALPINE_PACKAGES)
        Distro.UBUNTU -> aptAdd(DriverStore.UBUNTU_PACKAGES)
    }

    fun timezone(d: Distro) = add(d, "tzdata")
}
