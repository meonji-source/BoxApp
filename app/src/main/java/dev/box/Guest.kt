package dev.box

import android.content.Context
import java.io.File

/** Starts a shell command inside the installed system through proot. */
object Guest {
    fun rootfs(c: Context) = File(c.filesDir, "rootfs")

    fun proot(c: Context) = File(c.applicationInfo.nativeLibraryDir, "libproot.so")

    fun boxld(c: Context) = File(c.applicationInfo.nativeLibraryDir, "libboxld.so")

    /** boxld (seccomp, no tracer) is the default; create files/use-proot to go back to proot. */
    fun useBoxld(c: Context) = boxld(c).exists() && !File(c.filesDir, "use-proot").exists()

    /** The environment boxld reads: the guest root, itself, and the binds (guest path, or guest=host). */
    private fun boxEnv(c: Context, shm: File): List<String> = listOf(
        "BOX_ROOT=${rootfs(c).path}", "BOX_LD=${boxld(c).path}", "BOX_CWD=/root",
        "BOX_BINDS=/dev:/proc:/sys:/dev/shm=${shm.path}:/nb=${c.applicationInfo.nativeLibraryDir}") +
        // Debugging aid, off by default: create files/box-trace to log failed path calls and execs to /tmp/boxld-trace.txt in the guest.
        (if (File(c.filesDir, "box-trace").exists()) listOf("BOX_TRACE=${rootfs(c).path}/tmp/boxld-trace.txt") else emptyList()) +
        // Stand-in GPU on syscalls (tools/boxroot, BOX_DRM): on unless ~/.box-no-drm exists in the guest.
        (drmTree(c)?.let { listOf("BOX_DRM=${it.path}") } ?: emptyList()) +
        // The stand-in framebuffer and firmware logo for Plymouth (see Splash.kt); there only when the desktop's start-up has made them.
        (Splash.dir(c).takeIf { File(it, "fb0.geom").exists() }?.let { listOf("BOX_FB=${it.path}") } ?: emptyList())

    /**
     * The sysfs tree boxld serves for its stand-in render node (same content as tools/boxroot/drmtree.sh), made fresh each start.
     * Unless ~/.box-no-drm exists in the guest; null then, or if it cannot be written.
     */
    private fun drmTree(c: Context): File? {
        if (File(rootfs(c), "root/.box-no-drm").exists()) return null
        val d = File(c.filesDir, "drmtree")
        return runCatching {
            d.deleteRecursively()
            val g = File(d, "devices/platform/box-gpu"); val n = File(g, "drm/renderD128")
            listOf(n, File(d, "bus/platform"), File(d, "class/drm"), File(d, "dev/char"), File(d, "dri")).forEach { it.mkdirs() }
            File(g, "uevent").writeText("DRIVER=msm\nOF_NAME=box-gpu\nOF_FULLNAME=/box-gpu\nOF_COMPATIBLE_0=qcom,adreno\nOF_COMPATIBLE_N=1\nMODALIAS=of:Nbox-gpuT(null)Cqcom,adreno\n")
            File(n, "dev").writeText("226:128\n")
            File(n, "uevent").writeText("MAJOR=226\nMINOR=128\nDEVNAME=dri/renderD128\n")
            File(d, "dri/renderD128").writeText("")
            File(d, "fd-rdev0").writeText("")   // a stat through the node's descriptor says 0:0: see boxld.c (drm_fd0), Zink cannot match 226:128 to Turnip
            fun link(at: File, to: String) = java.nio.file.Files.createSymbolicLink(at.toPath(), java.nio.file.Paths.get(to))
            link(File(g, "subsystem"), "../../../bus/platform")
            link(File(n, "subsystem"), "../../../../../class/drm")
            link(File(n, "device"), "../..")
            link(File(d, "class/drm/renderD128"), "../../devices/platform/box-gpu/drm/renderD128")
            link(File(d, "dev/char/226:128"), "../../devices/platform/box-gpu/drm/renderD128")
            d
        }.getOrNull()
    }

    /**
     * Small files a desktop needs and the Alpine image lacks. Idempotent and cheap; runs before every start,
     * so systems installed by older versions get them too. Never overwrites what the user changed.
     */
    fun prepare(c: Context) {
        val root = rootfs(c)
        if (!File(root, "etc").isDirectory) return
        fun put(path: String, text: String, overwrite: Boolean = false) {
            val f = File(root, path)
            if (f.exists() && !overwrite) return
            runCatching { f.parentFile?.mkdirs(); f.writeText(text); if (path.startsWith("usr/local/bin/")) f.setExecutable(true, false) }
        }
        // D-Bus, KDE and Firefox identify the machine by this id.
        val id = File(root, "etc/machine-id").takeIf { it.isFile }?.readText()?.trim().orEmpty()
            .ifEmpty { java.util.UUID.randomUUID().toString().replace("-", "").also { put("etc/machine-id", it + "\n", true) } }
        put("var/lib/dbus/machine-id", id + "\n")
        // KDE looks the user up with getpwuid_r and takes the login shell from it.
        val pw = File(root, "etc/passwd")
        if (!pw.isFile || pw.readLines().none { it.startsWith("root:") })
            runCatching { pw.appendText("root:x:0:0:root:/root:/bin/sh\n") }
        put("etc/shells", "/bin/sh\n/bin/ash\n")
        put("etc/box/env.sh", ENV_SH, true)
        runCatching { put("usr/local/bin/start-kde", c.assets.open("box/start-kde.sh").bufferedReader().use { it.readText() }, true) }
        runCatching { put("usr/local/bin/box-display", c.assets.open("box/display.sh").bufferedReader().use { it.readText() }, true) }
        runCatching { put("usr/local/bin/box-clipboard", c.assets.open("box/clipboard.sh").bufferedReader().use { it.readText() }, true) }
        // Shows up in the application launcher as "Display (Box)".
        put("usr/share/applications/box-display.desktop",
            "[Desktop Entry]\nType=Application\nName=Display (Box)\nComment=Resolution and refresh rate\nExec=/usr/local/bin/box-display\nIcon=preferences-desktop-display\nTerminal=false\nCategories=Settings;\n", true)
        runCatching { put("usr/local/bin/box-diag", c.assets.open("box/diag.sh").bufferedReader().use { it.readText() }, true) }
        // Firefox gets Box's stand-in GPU device (libboxgbm), which it needs to share frames with the compositor,
        // and a GL version without the word "Mesa": Firefox's GfxInfo blocklists DMABUF surface export on every
        // Mesa driver as a broken driver (2022 Zink bugs), which would copy widget frames through wl_shm. The
        // spoof keeps the blocklist from matching, so frames are exported as dma-bufs instead (Zink renders
        // them, KWin imports them); the version still parses as GL 3.2 with driver version 25.1.9.
        // Video: the guest's VA-API driver (box_drv_video.so in /nb) hands pictures to the app, which decodes them
        // with MediaCodec. It talks to libva from /nb and needs the stand-in render node for vaGetDisplayDRM().
        put("usr/local/bin/firefox", "#!/bin/sh\n[ -x /usr/bin/firefox ] || { echo 'firefox is not installed (apk add firefox)' >&2; exit 127; }\n" +
            "[ -f /nb/libboxgbm.so ] && [ ! -e \"\$HOME/.box-no-gpu-apps\" ] && export LD_PRELOAD=\"/nb/libboxgbm.so\${LD_PRELOAD:+ \$LD_PRELOAD}\" MOZ_DRM_DEVICE=\"\${MOZ_DRM_DEVICE:-/dev/dri/renderD128}\" MOZ_GFX_SPOOF_GL_VERSION=\"\${MOZ_GFX_SPOOF_GL_VERSION:-OpenGL ES 3.2 (zink Vulkan) 25.1.9}\"\n" +
            "[ -f /nb/libva.so ] && export LIBVA_DRIVER_NAME=\"\${LIBVA_DRIVER_NAME:-libbox}\" LIBVA_DRIVERS_PATH=\"\${LIBVA_DRIVERS_PATH:-/nb}\" LD_LIBRARY_PATH=\"/nb\${LD_LIBRARY_PATH:+:\$LD_LIBRARY_PATH}\"\n" +
            // Firefox's VA-API probe is handed a render node by glxtest; with the stand-in GPU that only resolves when the
            // node is named (libboxgbm answers the queries that have no answer otherwise). See tools/boxgbm.
            "[ -e /dev/dri/renderD128 ] && export BOX_RENDER_NODE=\"\${BOX_RENDER_NODE:-/dev/dri/renderD128}\"\n" +
            "exec /usr/bin/firefox \"\$@\"\n", true)
        // Sound: ALSA's default device is libboxalsa, which hands raw PCM to a pipe that AudioBridge plays (see AudioBridge.kt).
        // It keeps its own time: a write only copies into a ring and the position it reports is what has really been delivered.
        // (ALSA's file plugin with a null slave blocked the program's write behind a lock that Firefox's audio clock needs.)
        put("etc/asound.conf", "pcm_type.box {\n  lib \"/nb/libboxalsa.so\"\n}\npcm.!default {\n  type box\n  file \"/tmp/box-audio.pcm\"\n}\n", true)
        // libva is opened by its versioned name, but Android only installs *.so files, so /nb carries the libraries
        // under plain names and /usr/lib (a default search path of the guest loader) links to them.
        listOf("libva.so.2" to "libva.so", "libva-drm.so.2" to "libva-drm.so", "libdrm.so.2" to "libdrm.so").forEach { (name, real) ->
            runCatching {
                val link = File(root, "usr/lib/$name")
                link.parentFile?.mkdirs()
                if (java.nio.file.Files.exists(link.toPath(), java.nio.file.LinkOption.NOFOLLOW_LINKS)) return@runCatching
                java.nio.file.Files.createSymbolicLink(link.toPath(), java.nio.file.Paths.get("/nb/$real"))
            }
        }
        put("etc/profile.d/box.sh", ". /etc/box/env.sh\n", true)
        put("root/.profile", ". /etc/box/env.sh\n")
        // Firefox starts without asking questions when a default profile already exists.
        put("root/.mozilla/firefox/profiles.ini",
            "[Profile0]\nName=default\nIsRelative=1\nPath=box.default\nDefault=1\n\n[General]\nStartWithLastProfile=1\nVersion=2\n")
        File(root, "root/.mozilla/firefox/box.default").mkdirs()
        // Firefox may not trust a GPU without a DRM render node; ask for GPU drawing. Written once, so it can be changed.
        if (File(root, "opt/mesa/lib/libEGL.so.1").exists())
            put("root/.mozilla/firefox/box.default/user.js", "user_pref(\"gfx.webrender.all\", true);\n")
        // Firefox asks the audio device for a 60 ms buffer (its default is 100 ms). Added to an existing user.js too, once, so a
        // value the user changed later stays; the 30 ms an earlier version added is raised to 60.
        File(root, "root/.mozilla/firefox/box.default/user.js").takeIf { it.isFile }?.let { f ->
            runCatching {
                val text = f.readText()
                val key = "user_pref(\"media.cubeb_latency_playback_ms\", "
                if (!text.contains("media.cubeb_latency_playback_ms")) f.appendText((if (text.endsWith("\n")) "" else "\n") + key + "60);\n")
                else if (text.contains(key + "30);")) f.writeText(text.replace(key + "30);", key + "60);"))
            }
        }
        // VA-API video decoding is off by default in Firefox; the guest driver in /nb makes it worth having.
        File(root, "root/.mozilla/firefox/box.default/user.js").takeIf { it.isFile }?.let { f ->
            runCatching {
                val text = f.readText()
                if (!text.contains("media.ffmpeg.vaapi.enabled"))
                    f.appendText((if (text.isEmpty() || text.endsWith("\n")) "" else "\n") +
                        "user_pref(\"media.ffmpeg.vaapi.enabled\", true);\n")
            }
        }
    }

    /** Variables for graphical programs. Sourced by login shells, and by interactive ones through ENV. */
    private const val ENV_SH = """# Written by Box. Edits are overwritten at the next start; put your own in ~/.profile after this line.
export SHELL=/bin/sh
export MOZ_ENABLE_WAYLAND=1
export QT_QPA_PLATFORM=wayland
export XDG_SESSION_TYPE=wayland
[ -x /usr/bin/Xwayland ] && export DISPLAY=:0
if [ -f /opt/turnip/icd.json ]; then export VK_ICD_FILENAMES=/opt/turnip/icd.json; fi
if [ -f /opt/mesa/lib/libEGL.so.1 ]; then
  export LD_LIBRARY_PATH=/opt/mesa/lib${'$'}{LD_LIBRARY_PATH:+:${'$'}LD_LIBRARY_PATH}
  export LIBGL_DRIVERS_PATH=/opt/mesa/lib/dri
  export LIBGL_KOPPER_DRI2=1
  export MESA_LOADER_DRIVER_OVERRIDE=zink
  export MESA_VK_WSI_DEBUG=sw
fi
if [ -f /nb/libva.so ]; then
  export LIBVA_DRIVER_NAME=libbox
  export LIBVA_DRIVERS_PATH=/nb
  export LD_LIBRARY_PATH=/nb${'$'}{LD_LIBRARY_PATH:+:${'$'}LD_LIBRARY_PATH}
fi
# The node glxtest names for the VA-API probe (libboxgbm's stand-in GPU; see tools/boxgbm).
[ -e /dev/dri/renderD128 ] && export BOX_RENDER_NODE=${'$'}{BOX_RENDER_NODE:-/dev/dri/renderD128}
"""

    /** [env] entries are NAME=value, added to the guest's clean environment. */
    fun process(c: Context, command: String, options: List<String> = emptyList(), env: List<String> = emptyList()): ProcessBuilder {
        prepare(c)
        val root = rootfs(c)
        val libs = c.applicationInfo.nativeLibraryDir
        val tmp = File(c.cacheDir, "proot").apply { mkdirs() }
        // Android has no /dev/shm, and wlroots (labwc) makes its shm files there with shm_open().
        val shm = File(c.cacheDir, "shm").apply { mkdirs() }
        // Stand-in render node: a desktop compositor is told to open it (see tools/boxgbm); it only has to exist.
        runCatching { File(shm, "box-render-node").takeIf { !it.exists() }?.createNewFile() }
        val gpu = if (File(root, "opt/turnip/icd.json").exists()) listOf("VK_ICD_FILENAMES=/opt/turnip/icd.json") else emptyList()
        val inner = listOf("/usr/bin/env", "-i", "HOME=/root", "SHELL=/bin/sh", "TERM=xterm", "PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin") +
            gpu + env + listOf("/bin/sh", "-c", command)
        if (useBoxld(c)) return ProcessBuilder(listOf(boxld(c).path) + inner).redirectErrorStream(true).apply {
            boxEnv(c, shm).forEach { val (k, v) = it.split("=", limit = 2); environment()[k] = v }
        }
        val args = listOf(proot(c).path) + options +
            listOf("--link2symlink", "-0", "-r", root.path, "-w", "/root",
                "-b", "/dev", "-b", "$shm:/dev/shm", "-b", "/proc", "-b", "/sys", "-b", "$libs:/nb") + inner
        return ProcessBuilder(args).redirectErrorStream(true).apply {
            environment()["PROOT_TMP_DIR"] = tmp.path
            // Our proot counts the paths and calls it translates and writes the busiest to this file every 5 s (guest: /dev/shm/proot-profile.txt).
            environment()["PROOT_PROFILE"] = File(shm, "proot-profile.txt").path
        }
    }

    /** An interactive shell for the in-app terminal: the argument list and environment to exec on a pty. */
    fun shell(c: Context): Pair<List<String>, List<String>> {
        prepare(c)
        val root = rootfs(c)
        val libs = c.applicationInfo.nativeLibraryDir
        val tmp = File(c.cacheDir, "proot").apply { mkdirs() }
        val shm = File(c.cacheDir, "shm").apply { mkdirs() }
        // Stand-in render node: a desktop compositor is told to open it (see tools/boxgbm); it only has to exist.
        runCatching { File(shm, "box-render-node").takeIf { !it.exists() }?.createNewFile() }
        val gpu = if (File(root, "opt/turnip/icd.json").exists()) listOf("VK_ICD_FILENAMES=/opt/turnip/icd.json") else emptyList()
        val inner = listOf("/usr/bin/env", "-i", "HOME=/root", "TERM=xterm-256color", "COLORTERM=truecolor", "LANG=C.UTF-8",
            "SHELL=/bin/sh", "ENV=/etc/box/env.sh", "PS1=\\u@box:\\w# ", "PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin") +
            gpu + listOf("/bin/sh")
        if (useBoxld(c)) return (listOf(boxld(c).path) + inner) to (boxEnv(c, shm) + "PATH=/system/bin")
        val argv = listOf(proot(c).path, "--link2symlink", "-0", "-r", root.path, "-w", "/root",
            "-b", "/dev", "-b", "$shm:/dev/shm", "-b", "/proc", "-b", "/sys", "-b", "$libs:/nb") + inner
        return argv to listOf("PROOT_TMP_DIR=${tmp.path}", "PROOT_PROFILE=${File(shm, "proot-profile.txt").path}", "PATH=/system/bin")
    }
}
