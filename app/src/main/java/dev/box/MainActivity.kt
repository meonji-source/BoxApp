package dev.box

import android.app.AlertDialog
import android.content.ClipData
import android.content.ClipboardManager
import android.content.Intent
import android.net.Uri
import android.provider.OpenableColumns
import android.os.Bundle
import android.view.KeyEvent
import android.widget.Toast
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import org.apache.commons.compress.archivers.tar.TarArchiveInputStream
import org.apache.commons.compress.compressors.gzip.GzipCompressorInputStream
import org.apache.commons.compress.compressors.xz.XZCompressorInputStream
import java.io.*
import java.net.URL
import java.nio.file.Files
import java.nio.file.LinkOption

private const val ALPINE_URL = "https://dl-cdn.alpinelinux.org/alpine/v3.22/releases/aarch64/alpine-minirootfs-3.22.2-aarch64.tar.gz"
private const val DEBIAN_URL = "https://raw.githubusercontent.com/debuerreotype/docker-debian-artifacts/dist-arm64v8/trixie/slim/oci/blobs/rootfs.tar.gz"
private const val DRIVER_PAGE = "https://github.com/meonji-source/BoxApp/releases/tag/turnip-latest"
private const val PICK_ADDON = 1
private const val PICK_SYSTEM = 2
private const val PICK_MEDIA = 3
/** Alpine mirrors answer "temporary error" now and then; refresh the index and retry a few times. */
private fun apkAdd(pkgs: String) =
    // fc-cache cannot write its cache here; apk records the failed trigger and then ends every later run
    // with "1 error" (exit 1). So: stub fc-cache, and count the
    // job as done when every requested package is installed (the leftover error is only that trigger).
    "have() { m=; for p in $pkgs; do apk info -e \$p >/dev/null 2>&1 || m=1; done; [ -z \"\$m\" ]; }; " +
    "for i in 1 2 3 4 5; do " +
    "if [ -f /usr/bin/fc-cache ] && ! grep -q BOX_STUB /usr/bin/fc-cache; then printf '#!/bin/sh\\n# BOX_STUB\\nexit 0\\n' > /usr/bin/fc-cache; chmod 755 /usr/bin/fc-cache; fi; " +
    "apk update >/dev/null 2>&1; apk add $pkgs && exit 0; " +
    "if have; then echo 'packages installed (ignoring the font-cache trigger error)'; exit 0; fi; " +
    "echo \"apk failed, retry \$i/5\"; sleep 3; done; exit 1"

private val DESKTOP_CMD = apkAdd("labwc foot xkeyboard-config font-dejavu weston-clients coreutils")
/** KDE Plasma 6. Big (well over a gigabyte), and drawn in software. */
private val KDE_CMD = apkAdd("kwin plasma-workspace plasma-desktop plasma-workspace-wallpapers breeze breeze-icons dbus wl-clipboard xclip foot font-dejavu xkeyboard-config coreutils")

/** The everyday KDE programs: System Settings, files, terminal, editor, and so on. One at a time, so a name this Alpine lacks is skipped, not fatal. */
private const val KDE_APPS = "systemsettings kscreen dolphin konsole kate kdialog kinfocenter plasma-systemmonitor ark gwenview spectacle kcalc xwayland xkbcomp xdpyinfo xeyes plymouth plymouth-themes"
private val KDE_APPS_CMD =
    "if [ -f /usr/bin/fc-cache ] && ! grep -q BOX_STUB /usr/bin/fc-cache; then printf '#!/bin/sh\\n# BOX_STUB\\nexit 0\\n' > /usr/bin/fc-cache; chmod 755 /usr/bin/fc-cache; fi; " +
    "apk update >/dev/null 2>&1; for p in $KDE_APPS; do apk info -e \$p >/dev/null 2>&1 || apk add \$p >/dev/null 2>&1 || apk info -e \$p >/dev/null 2>&1 || echo \"skipped \$p\"; done; true"

/** The screens live in Bios.kt; this class holds the work (install, run, Wayland) and the state they show. */
class MainActivity : ComponentActivity(), BoxController {
    external fun probe(): String
    external fun probe2(): String
    external fun probe3(root: String): String
    external fun nativeStat(p: String, n: Int): Long
    companion object { init { System.loadLibrary("probe") } }

    override val state = BoxState()
    override val terminal by lazy { TerminalSession(this) }
    private var toTerminal = false          // while a diagnostic runs, its output also goes to the terminal
    private var setupRequested = false      // F2 or both volume keys during launch
    private val held = HashSet<Int>()
    private var rootBytes: Long? = null
    private var password = ""              // typed in Setup, used once, never stored
    private val prefs by lazy { getSharedPreferences("box", MODE_PRIVATE) }
    private var counting = false
    private var busy = false   // one job at a time
    private var pendingDriver = Driver.TURNIP   // which driver the file picker is for
    private var mediaUri: Uri? = null           // the image file chosen in the installer
    private var installerAfterPick = false      // Boot from image > file: open the installer once a file is chosen
    private val rootfs get() = Guest.rootfs(this)

    private fun say(s: String) {
        runOnUiThread { state.log = (state.log + s + "\n").takeLast(60_000) }
        if (toTerminal) terminal.print(s + "\n")
    }

    /** A task whose output is shown in the Terminal tab. */
    private fun termTask(label: String, f: () -> Unit) = task(label) {
        toTerminal = true
        try { f() } finally { toTerminal = false }
    }

    /** Runs one job at a time off the UI thread. */
    private fun task(label: String, f: () -> Unit) {
        if (busy) { toast("Still working, please wait"); return }
        setBusy(label)
        Thread {
            try { f() }
            catch (e: FileNotFoundException) {
                say("ERROR: not found: ${e.message}")
                say("Links to a private GitHub repo only work signed in. Download the file in your browser, then use \"Choose downloaded file\".")
            }
            catch (e: Throwable) { say("ERROR: $e") }
            finally { runOnUiThread { setBusy(null) } }
        }.start()
    }

    private fun setBusy(label: String?) {
        busy = label != null
        state.busy = busy
        state.step = ""
        state.progress = -1f
        if (label != null) state.status = label else refreshStatus()
    }

    private fun installed() = listOf("bin", "usr").any { Files.exists(File(rootfs, it).toPath(), LinkOption.NOFOLLOW_LINKS) }
    private fun alpine() = File(rootfs, "etc/alpine-release").exists()

    private fun part(d: Driver) = DriverStore.read(rootfs, d)

    private fun refreshStatus() {
        val ok = installed()
        val name = if (!ok) "" else runCatching {
            File(rootfs, "etc/os-release").readLines().first { it.startsWith("PRETTY_NAME=") }.substringAfter('=').trim('"')
        }.getOrDefault("Linux")
        state.health = Health(
            system = ok, name = name, alpine = ok && alpine(),
            desktop = File(rootfs, "usr/bin/labwc").exists(),
            turnip = part(Driver.TURNIP), zink = part(Driver.ZINK),
            bundledTurnip = DriverStore.bundled(this, Driver.TURNIP)?.version,
            bundledZink = DriverStore.bundled(this, Driver.ZINK)?.version,
        )
        state.status = if (ok) name else "No system installed."
        if (!busy) { rootBytes = null; refreshInfo() }
    }

    private fun toast(s: String) = Toast.makeText(this, s, Toast.LENGTH_SHORT).show()

    override fun onCreate(b: Bundle?) {
        super.onCreate(b)
        window.statusBarColor = 0xFF0E1A1A.toInt()
        window.navigationBarColor = 0xFF0E1A1A.toInt()
        @Suppress("DEPRECATION")
        window.decorView.systemUiVisibility = 0
        state.profile = ProfileRules.clean(Profile(
            prefs.getString("hostname", "") ?: "", prefs.getString("username", "") ?: "",
            prefs.getString("timezone", "") ?: "", prefs.getString("keyboard", "") ?: ""))
        state.fpsOverlay = prefs.getBoolean("fps_overlay", false)
        refreshStatus()
        refreshInfo()
        // Every normal launch plays the start-up screen and boots the desktop. Setup opens only on request,
        // or when there is nothing to boot.
        state.screen = if (state.health.ready) Screen.LAUNCH else Screen.SETUP
        if (!state.health.ready) state.setupTab = "Boot"
        setContent { BoxApp(this@MainActivity) }
        task("Checking install...") { RootfsDirs.recover(rootfs) }
    }

    override fun onDestroy() { if (terminal.running) terminal.stop(); super.onDestroy() }

    /** During the launch screen, F2 or both volume keys held together open Setup. */
    override fun dispatchKeyEvent(e: KeyEvent): Boolean {
        if (state.screen == Screen.LAUNCH) {
            val k = e.keyCode
            val volume = k == KeyEvent.KEYCODE_VOLUME_UP || k == KeyEvent.KEYCODE_VOLUME_DOWN
            if (e.action == KeyEvent.ACTION_DOWN) {
                if (k == KeyEvent.KEYCODE_F2) { enterSetup(); return true }
                if (volume) { held.add(k); if (held.size == 2) enterSetup(); return true }
            } else if (e.action == KeyEvent.ACTION_UP && volume) { held.remove(k); return true }
        }
        return super.dispatchKeyEvent(e)
    }

    private fun enterSetup() { setupRequested = true; state.screen = Screen.SETUP }

    // ---- What the screens can ask for ----

    override val reduceMotion: Boolean
        get() = android.provider.Settings.Global.getFloat(contentResolver, android.provider.Settings.Global.ANIMATOR_DURATION_SCALE, 1f) == 0f

    override fun usePreset(alpine: Boolean) { state.url = if (alpine) ALPINE_URL else DEBIAN_URL }

    override fun installSystem() {
        val u = state.url.trim().ifEmpty { ALPINE_URL }
        val go = { task("Installing system...") { install(u) } }
        if (!installed()) go()
        else AlertDialog.Builder(this).setTitle("Replace the current system?")
            .setMessage("Everything inside it is deleted once the new one has installed.")
            .setPositiveButton("Replace") { _, _ -> go() }.setNegativeButton("Cancel", null).show()
    }

    override fun installDesktop() = task("Installing desktop...") { requireSystem(); requireAlpine(); run(DESKTOP_CMD) }

    override fun installBundled(d: Driver) = task("Installing ${d.title}...") { installDriver(d) }

    override fun installDriverFromUrl(d: Driver) {
        val u = state.driverUrl.trim()
        if (u.isEmpty()) { toast("Paste a link first"); return }
        task("Installing ${d.title}...") { installDriver(d, "link") { download(u) } }
    }

    /** Everything that is missing, in order: system, desktop, then each GPU driver from the copy inside the app. */
    override fun installEverything() = everything(null)

    private fun everything(system: (() -> InputStream)?) = task("Setting up Box...") {
        if (system == null && installed() && !alpine()) throw IOException("Install everything works with the Alpine system. Use Tools > Advanced for another one.")
        val fresh = system != null || !installed()   // a new system starts empty, so everything after it is needed
        val plan = ArrayList<Pair<String, () -> Unit>>()
        if (fresh) plan.add("Linux system" to { if (system != null) installFrom(system) else install(state.url.trim().ifEmpty { ALPINE_URL }) })
        if (fresh) plan.add("Account" to { applyProfile() })
        if (fresh || !File(rootfs, "usr/bin/labwc").exists()) plan.add("Desktop" to { run(DESKTOP_CMD) })
        for (d in Driver.values()) {
            if (!fresh && File(rootfs, d.marker).exists()) continue
            if (DriverStore.bundled(this, d) == null) { say("This build has no bundled ${d.title}; add it from its page."); continue }
            plan.add(d.title to { installDriver(d) })
        }
        if (plan.isEmpty()) { say("Everything is already installed."); return@task }
        plan.forEachIndexed { i, (label, work) ->
            runOnUiThread { state.step = "Step ${i + 1} of ${plan.size}: $label"; state.progress = i / plan.size.toFloat() }
            work()
        }
        runOnUiThread { state.progress = 1f; state.step = "Done" }
        say("All set.")
    }

    // ---- The guided installer ----

    override fun openInstaller() { state.screen = Screen.INSTALLER }

    override fun closeInstaller() { state.setupTab = "Boot"; state.screen = Screen.SETUP }

    override fun go(screen: Screen) { state.screen = screen }

    override fun bootFromImage(source: InstallSource) {
        state.bootSource = source
        if (source == InstallSource.FILE) { installerAfterPick = true; pickInstallMedia() } else state.screen = Screen.INSTALLER
    }

    override fun copyLog() {
        (getSystemService(CLIPBOARD_SERVICE) as ClipboardManager).setPrimaryClip(ClipData.newPlainText("box", state.log))
        toast("Copied")
    }

    override fun clearLog() { state.log = "" }

    /** The finished install boots like any other launch: the start-up screen, then the desktop. */
    override fun restart() { setupRequested = false; state.screen = Screen.LAUNCH }

    override fun pickInstallMedia() {
        val i = Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*")
        runCatching { startActivityForResult(i, PICK_MEDIA) }.onFailure { toast("No file picker found on this device") }
    }

    private fun displayName(uri: Uri): String = runCatching {
        contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use { c ->
            if (c.moveToFirst()) c.getString(0) else null
        }
    }.getOrNull() ?: uri.lastPathSegment ?: "image"

    /** Like Install everything, but always from a fresh system, and only the drivers that were chosen. */
    override fun runInstall(source: InstallSource, drivers: Set<Driver>, desktop: DesktopKind) {
        var fileOpen: (() -> InputStream)? = null
        if (source == InstallSource.FILE) {
            val uri = mediaUri
            if (uri == null) { toast("Choose an image file first"); return }
            fileOpen = { contentResolver.openInputStream(uri) ?: throw IOException("Cannot open the chosen file") }
        }
        val link = if (source == InstallSource.LINK) state.url.trim() else ALPINE_URL
        if (link.isEmpty()) { toast("Paste a link first"); return }
        val open = fileOpen
        state.log = ""
        state.installResult = 0
        task("Installing Box...") {
          try {
            val plan = ArrayList<Pair<String, () -> Unit>>()
            plan.add("Linux system" to { if (open != null) installFrom(open) else install(link) })
            plan.add("Account" to { applyProfile() })
            plan.add("Desktop" to {
                run(DESKTOP_CMD)
                writeDesktopChoice(DesktopKind.LABWC)
            })
            if (desktop == DesktopKind.KDE) plan.add("KDE Plasma" to {
                run(KDE_CMD)
                writeDesktopChoice(DesktopKind.KDE)   // only once the packages are in; otherwise the minimal desktop still starts
            })
            if (desktop == DesktopKind.KDE) plan.add("KDE apps (Settings, Files, Terminal, Editor)" to { run(KDE_APPS_CMD) })
            for (d in Driver.values()) {
                if (d !in drivers) continue
                if (DriverStore.bundled(this, d) == null) { say("This build has no bundled ${d.title}; skipped."); continue }
                plan.add(d.title to { installDriver(d) })
            }
            plan.forEachIndexed { i, (label, work) ->
                runOnUiThread { state.step = "Step ${i + 1} of ${plan.size}: $label"; state.progress = i / plan.size.toFloat() }
                work()
            }
            runOnUiThread { state.progress = 1f; state.step = "Done"; state.installResult = 1 }
            say("All set.")
          } catch (e: Throwable) {
            runOnUiThread { state.installResult = -1 }
            throw e   // task() prints it in the log
          }
        }
    }

    override fun setProfile(p: Profile) {
        val c = ProfileRules.clean(p)
        state.profile = c
        prefs.edit().putString("hostname", c.hostname).putString("username", c.username)
            .putString("timezone", c.timezone).putString("keyboard", c.keyboard).apply()
    }

    override fun setPassword(pw: String) { password = pw; state.passwordSet = pw.isNotEmpty() }

    override fun applyAccount() = task("Applying account...") { requireSystem(); applyProfile() }

    /**
     * Hostname, timezone, the user and the password, inside the system. The password goes through a private
     * file that `chpasswd` reads and deletes, so it is never on a command line or in the log.
     */
    private fun applyProfile() {
        val p = state.profile
        if (!alpine()) { say("Account setup works with the Alpine system; skipped."); return }
        say("Setting up ${p.username.ifEmpty { "root" }}@${p.hostname}")
        if (p.timezone != "UTC" && !File(rootfs, "usr/share/zoneinfo/${p.timezone}").exists()) run(apkAdd("tzdata"), quiet = true)
        val pw = password
        val file = File(rootfs, ProfileRules.PASSWORD_FILE.trimStart('/'))
        try {
            if (pw.isNotEmpty()) {
                file.parentFile?.mkdirs()
                file.writeText("${ProfileRules.passwordTarget(p)}:$pw\n")
                file.setReadable(false, false); file.setReadable(true, true)
            }
            for (c in ProfileRules.setupCommands(p, pw.isNotEmpty())) run(c, quiet = false)
            if (pw.isNotEmpty()) runOnUiThread { password = ""; state.passwordSet = false }
        } finally { file.delete() }
    }

    override fun pickSystemFile() {
        val i = Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*")
        runCatching { startActivityForResult(i, PICK_SYSTEM) }.onFailure { say("No file picker found on this device") }
    }

    override fun runCheck(command: String) = task("Running...") { requireSystem(); say("$ $command"); run(command) }

    override fun testGpu() = task("Testing the GPU...") { gpuTest() }

    /** The frame-rate counter is a setting, not a session thing: it survives restarts. */
    override fun toggleFpsOverlay() {
        state.fpsOverlay = !state.fpsOverlay
        prefs.edit().putBoolean("fps_overlay", state.fpsOverlay).apply()
    }

    override fun servicesToggle() {
        if (!installed()) { toast("Install a system first"); return }
        if (!File(Guest.proot(this).parentFile, "libboxd.so").exists()) { toast("This build has no service supervisor"); return }
        if (ServicesService.running) ServicesService.stop(this) else ServicesService.start(this)
    }

    override fun servicesRefresh() {
        state.servicesOn = ServicesService.running
        if (!ServicesService.running) { state.services = emptyList(); return }
        Thread {
            try {
                val p = Guest.process(this, "/nb/libboxd.so systemctl list-plain").start()
                p.outputStream.close()
                val rows = p.inputStream.bufferedReader().readLines().mapNotNull {
                    val f = it.split('\t'); if (f.size >= 4) Svc(f[0], f[1], f[2], f[3]) else null
                }
                p.waitFor()
                runOnUiThread { state.services = rows }
            } catch (_: Throwable) {}
        }.start()
    }

    override fun serviceAction(verb: String, name: String) {
        Thread {
            val p = Guest.process(this, "/nb/libboxd.so systemctl $verb $name").start()
            p.outputStream.close()
            val out = p.inputStream.bufferedReader().readText().trim()
            p.waitFor()
            if (out.isNotEmpty()) say(out)
            servicesRefresh()
        }.start()
    }

    override fun show(command: String, fullscreen: Boolean) {
        if (!installed() || !alpine()) toast("Install the Alpine system first")
        else if (busy) toast("Still working, please wait")
        else startActivity(Intent(this, WaylandActivity::class.java).putExtra(WaylandActivity.COMMAND, command).putExtra(WaylandActivity.FULLSCREEN, fullscreen))
    }

    // A whole desktop (labwc, drawn in software) inside the Wayland screen, with a terminal (foot). Leaving Setup
    // or finishing the launch screen ends here; Back from the desktop returns to the launcher, like shutting down.
    private fun choiceFile() = File(rootfs, "etc/box/desktop")

    private fun writeDesktopChoice(kind: DesktopKind) {
        choiceFile().parentFile?.mkdirs()
        choiceFile().writeText(kind.name.lowercase() + "\n")
    }

    /** What starts: KDE if it was chosen and is really there, otherwise the minimal desktop. */
    private fun desktopKind(): DesktopKind {
        val chose = runCatching { choiceFile().readText().trim() }.getOrDefault("")
        val there = File(rootfs, "usr/bin/kwin_wayland").exists() && File(rootfs, "usr/bin/plasmashell").exists()
        return if (chose == "kde" && there) DesktopKind.KDE else DesktopKind.LABWC
    }

    override fun startDesktop() {
        if (!installed() || !alpine()) { toast("Install the Alpine system first"); return }
        if (busy) { toast("Still working, please wait"); return }
        val command = if (desktopKind() == DesktopKind.KDE) "${keyboardEnv()}TZ=${state.profile.timezone} sh /usr/local/bin/start-kde"
            else "${keyboardEnv()}WLR_BACKENDS=wayland WLR_RENDERER=pixman WLR_NO_HARDWARE_CURSORS=1 LIBSEAT_BACKEND=noop labwc -s foot"
        startActivity(Intent(this, WaylandActivity::class.java)
            .putExtra(WaylandActivity.COMMAND, command)
            .putExtra(WaylandActivity.FULLSCREEN, true))
        @Suppress("DEPRECATION") overridePendingTransition(0, 0)     // the logo is in the same place on both screens: no cross-fade between them
        finish()
    }

    /** The chosen keyboard layout for the desktop, if the installed system has it (an unknown one would break typing). */
    private fun keyboardEnv(): String {
        val kb = state.profile.keyboard
        return if (kb != "us" && File(rootfs, "usr/share/X11/xkb/symbols/$kb").exists()) "XKB_DEFAULT_LAYOUT=$kb " else ""
    }

    override fun launchDone() {
        if (setupRequested || !state.health.ready) state.screen = Screen.SETUP else startDesktop()
    }

    override fun closeBox() = finishAffinity()

    // OpenGL goes through Zink (OpenGL on top of Vulkan).
    override fun showOpenGlTriangle() {
        if (!File(rootfs, "opt/mesa/lib/libEGL.so.1").exists()) toast("Install Zink first (Home)")
        else show("LD_LIBRARY_PATH=/opt/mesa/lib LIBGL_DRIVERS_PATH=/opt/mesa/lib/dri LIBGL_KOPPER_DRI2=1 " +
            "MESA_LOADER_DRIVER_OVERRIDE=zink MESA_VK_WSI_DEBUG=sw LD_PRELOAD=/nb/libgputest_sigdump.so weston-simple-egl")
    }

    override fun terminalRun(command: String) { terminal.run(command) }

    override fun diagnostics(kind: Int) = task(if (kind == 2 || kind == 3) "Benchmarking..." else "Probing...") {
        when (kind) {
            0 -> say(probe())
            1 -> say(probe2())
            2 -> { requireSystem(); bench() }
            3 -> { requireSystem(); bench3() }
            4 -> eglInfo()
            5 -> androidVulkan()
            7 -> dmabufToAndroid()
            8 -> {
                val r = File(cacheDir, "p3root"); File(r, "etc").mkdirs(); File(r, "etc/x").writeText("x")
                say(probe3(r.path))
            }
            9 -> boxld()
            else -> zeroCopy()
        }
    }

    /** Runs real programs from the installed system through boxld (no proot) and times fork+exec against what proot costs. */
    private fun boxld() {
        requireSystem()
        val ld = File(applicationInfo.nativeLibraryDir, "libboxld.so")
        if (!ld.exists()) { say("libboxld.so missing from this build"); return }
        val shm = File(cacheDir, "shm").apply { mkdirs() }
        val script = """
            echo "uid: `id -u` (0 is the fake root)"; pwd; ls -l /bin/sh; cat /etc/alpine-release
            echo "exe: `readlink /proc/self/exe`"
            sh -c 'echo nested sh: ok'
            printf '#!/bin/sh
echo script: ok
' > /tmp/boxld-s.sh; chmod +x /tmp/boxld-s.sh; /tmp/boxld-s.sh
            apk --version; ls /nb | head -3; ls /dev/shm | head -2
            t0=${'$'}(date +%s)
            i=0; while [ ${'$'}i -lt 1000 ]; do /bin/true; i=${'$'}((i+1)); done
            t1=${'$'}(date +%s)
            echo "1000 fork+exec: ${'$'}((t1-t0)) s  (about ${'$'}(( (t1-t0)*1000 )) us each; proot is several ms each)"
            t0=${'$'}t1; i=0; while [ ${'$'}i -lt 100000 ]; do [ -e /etc/passwd ]; i=${'$'}((i+1)); done
            t1=${'$'}(date +%s)
            echo "100000 stat: ${'$'}((t1-t0)) s  (about ${'$'}(( (t1-t0)*10 )) us each; proot was 156 us each)"
        """.trimIndent()
        val pb = ProcessBuilder(ld.path, "/bin/sh", "-c", script).redirectErrorStream(true)
        pb.directory(cacheDir)
        pb.environment().apply {
            put("BOX_ROOT", Guest.rootfs(this@MainActivity).path)
            put("BOX_LD", ld.path); put("BOX_CWD", "/root")
            put("BOX_BINDS", "/dev:/proc:/sys:/dev/shm=${shm.path}:/nb=${applicationInfo.nativeLibraryDir}")
            put("HOME", "/root"); put("PATH", "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin")
        }
        val p = pb.start()
        p.inputStream.bufferedReader().forEachLine { say(it) }
        say("exit ${p.waitFor()}")
    }

    private fun androidVulkan() {
        val exe = File(applicationInfo.nativeLibraryDir, "libvkprobe.so")
        if (!exe.exists()) { say("libvkprobe.so missing from this build"); return }
        val p = ProcessBuilder(exe.path).redirectErrorStream(true).start()
        p.inputStream.bufferedReader().forEachLine { say(it) }
        say("exit ${p.waitFor()}")
    }


    // The other direction: the Linux GPU driver allocates and draws a buffer (as a desktop compositor does) and Android imports it.
    private fun dmabufToAndroid() {
        requireSystem()
        val server = File(applicationInfo.nativeLibraryDir, "libdmabufserver.so")
        if (!server.exists()) { say("libdmabufserver.so missing from this build"); return }
        val shm = File(cacheDir, "shm").apply { mkdirs() }
        val sock = File(shm, "dmabuf.sock").also { it.delete() }   // a leftover file would make the guest connect before the server listens
        val p = ProcessBuilder(server.path, sock.path).redirectErrorStream(true).start()
        val reader = Thread { try { p.inputStream.bufferedReader().forEachLine { say("[android] $it") } } catch (e: IOException) { /* the server was stopped */ } }.also { it.start() }
        for (i in 0 until 50) { if (sock.exists()) break; Thread.sleep(100) }
        run("LD_LIBRARY_PATH=/opt/mesa/lib MESA_LOADER_DRIVER_OVERRIDE=zink GALLIUM_DRIVER=zink /nb/libgputest_gbmsend.so /dev/shm/dmabuf.sock")
        // The server only waits for a guest; if none came, stop it instead of leaving the app waiting on its output.
        val ended = p.waitFor(8, java.util.concurrent.TimeUnit.SECONDS)
        if (!ended) p.destroy()
        reader.join(3000)
        say("android side exit ${if (ended) p.exitValue() else "stopped (no result from the guest)"}")
    }

    // Android allocates a hardware buffer and hands it to the Linux GPU driver, which draws into it; Android then reads it back.
    private fun zeroCopy() {
        requireSystem()
        val server = File(applicationInfo.nativeLibraryDir, "libahbserver.so")
        if (!server.exists()) { say("libahbserver.so missing from this build"); return }
        val shm = File(cacheDir, "shm").apply { mkdirs() }
        val sock = File(shm, "ahb.sock").also { it.delete() }
        val p = ProcessBuilder(server.path, sock.path).redirectErrorStream(true).start()
        val reader = Thread { try { p.inputStream.bufferedReader().forEachLine { say("[android] $it") } } catch (e: IOException) { /* the server was stopped */ } }.also { it.start() }
        for (i in 0 until 50) { if (sock.exists()) break; Thread.sleep(100) }
        run("/nb/libgputest_ahbclient.so /dev/shm/ahb.sock")
        // The server only waits for a guest; if none came, stop it instead of leaving the app waiting on its output.
        val ended = p.waitFor(8, java.util.concurrent.TimeUnit.SECONDS)
        if (!ended) p.destroy()
        reader.join(3000)
        say("android side exit ${if (ended) p.exitValue() else "stopped (no result from the guest)"}")
    }

    private fun eglInfo() {
        val d = android.opengl.EGL14.eglGetDisplay(android.opengl.EGL14.EGL_DEFAULT_DISPLAY)
        val v = IntArray(2)
        android.opengl.EGL14.eglInitialize(d, v, 0, v, 1)
        val ext = android.opengl.EGL14.eglQueryString(d, android.opengl.EGL14.EGL_EXTENSIONS).split(' ').filter { it.isNotBlank() }
        say("EGL ${v[0]}.${v[1]}, ${ext.size} extensions")
        for (k in listOf("EGL_EXT_image_dma_buf_import", "EGL_EXT_image_dma_buf_import_modifiers", "EGL_ANDROID_image_native_buffer",
            "EGL_KHR_image_base", "EGL_ANDROID_native_fence_sync", "EGL_KHR_fence_sync", "EGL_EXT_protected_content"))
            say("  ${if (k in ext) "yes" else "NO "} $k")
        say("all: " + ext.joinToString(" "))
    }

    override fun copyReport() {
        (getSystemService(CLIPBOARD_SERVICE) as ClipboardManager).setPrimaryClip(ClipData.newPlainText("box", sysInfoReport(state.info, state.health)))
        toast("Copied")
    }

    override fun refreshInfo() {
        state.info = collectSysInfo(this, rootBytes)
        if (rootBytes == null && !counting && installed()) {
            counting = true
            Thread {
                val n = try { rootfs.walkTopDown().filter { it.isFile }.sumOf { it.length() } } catch (_: Throwable) { 0L }
                rootBytes = n; counting = false
                runOnUiThread { state.info = collectSysInfo(this, n) }
            }.start()
        }
    }

    // ---- The work ----

    override fun openDriverPage() {
        runCatching { startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(DRIVER_PAGE))) }
            .onFailure { say("No browser found. Open $DRIVER_PAGE") }
    }

    override fun pickDriver(d: Driver) {
        pendingDriver = d
        val i = Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*")
        runCatching { startActivityForResult(i, PICK_ADDON) }.onFailure { say("No file picker found on this device") }
    }

    override fun onActivityResult(request: Int, result: Int, data: Intent?) {
        super.onActivityResult(request, result, data)
        if (request == PICK_MEDIA && (result != RESULT_OK || data?.data == null)) installerAfterPick = false   // the picker was cancelled
        val uri = data?.data ?: return
        if (result != RESULT_OK) return
        val open = { contentResolver.openInputStream(uri) ?: throw IOException("Cannot open the chosen file") }
        when (request) {
            PICK_SYSTEM -> everything(open)
            PICK_MEDIA -> { mediaUri = uri; state.mediaName = displayName(uri); if (installerAfterPick) { installerAfterPick = false; state.screen = Screen.INSTALLER } }
            PICK_ADDON -> { val d = pendingDriver; task("Installing ${d.title}...") { installDriver(d, "file", open) } }
        }
    }

    /**
     * Unpacks one GPU driver into the system, records where it came from, and (on Alpine) installs the
     * libraries it needs. With no [open], the copy shipped inside the app is used.
     */
    private fun installDriver(d: Driver, source: String = "bundled", open: (() -> InputStream)? = null) {
        requireSystem()
        val version: String
        val input: InputStream
        if (open != null) {
            version = ""
            input = open()
        } else {
            val b = DriverStore.bundled(this, d) ?: throw IOException("This build of Box has no bundled ${d.title}.")
            version = b.version
            input = DriverStore.open(this, b)
        }
        say("Installing ${d.title}")
        val n = unpack(input, rootfs)
        say("Unpacked $n entries.")
        if (!File(rootfs, d.marker).exists()) throw IOException("That is not a ${d.title} build (${d.marker} is missing).")
        DriverStore.write(rootfs, d, version, source)
        if (alpine()) { say("Installing the libraries ${d.title} needs"); run(apkAdd(DriverStore.ALPINE_PACKAGES)) }
    }

    private fun requireAlpine() {
        if (!alpine()) throw IOException("This needs the Alpine system.")
    }

    /** Runs the bundled test programs inside the system. They are built for Alpine (musl). */
    private fun gpuTest() {
        requireSystem()
        if (!alpine()) throw IOException("The GPU tests need the Alpine system.")
        if (!File(rootfs, "opt/turnip/icd.json").exists()) throw IOException("Install Turnip first (Home).")
        say("--- Vulkan compute ---")
        run("/nb/libgputest_vk.so")
        say("--- OpenGL through Zink ---")
        run("MESA_LOADER_DRIVER_OVERRIDE=zink GALLIUM_DRIVER=zink /nb/libgputest_gl.so")
        say("--- OpenGL drawing into a shared dma-buf (what a desktop compositor needs) ---")
        run("MESA_LOADER_DRIVER_OVERRIDE=zink GALLIUM_DRIVER=zink /nb/libgputest_egldmabuf.so")
        say("--- GBM device and EGL on it (what nested KWin opens first) ---")
        run("LD_LIBRARY_PATH=/opt/mesa/lib MESA_LOADER_DRIVER_OVERRIDE=zink GALLIUM_DRIVER=zink /nb/libgputest_gbm.so")
    }

    private fun requireSystem() {
        if (!installed()) throw IOException("Install a Linux system first (Home).")
    }

    /** wipe=true: fresh rootfs, swapped in only after it unpacks fully. wipe=false: unpack an add-on tarball (e.g. GPU driver) over the existing rootfs. */
    private fun install(u: String, wipe: Boolean = true) {
        say("Downloading $u")
        var n = 0
        if (wipe) {
            RootfsDirs.replace(rootfs) { dir ->
                n = unpack(download(u), dir)
                // Guards against e.g. an add-on URL left in the box, which would replace the whole system.
                if (listOf("bin", "usr").none { Files.exists(File(dir, it).toPath(), LinkOption.NOFOLLOW_LINKS) })
                    throw IOException("Not a rootfs image (no bin/ or usr/). Existing install kept.")
                writeNetConfig(dir)
            }
        } else {
            rootfs.mkdirs()
            n = unpack(download(u), rootfs)
        }
        say("Installed $n entries.")
    }

    /** Replaces the system with the image from [open]; the old one stays until the new one has unpacked fully. */
    private fun installFrom(open: () -> InputStream) {
        var n = 0
        RootfsDirs.replace(rootfs) { dir ->
            n = unpack(open(), dir)
            if (listOf("bin", "usr").none { Files.exists(File(dir, it).toPath(), LinkOption.NOFOLLOW_LINKS) })
                throw IOException("Not a rootfs image (no bin/ or usr/). Existing install kept.")
            writeNetConfig(dir)
        }
        say("Installed $n entries.")
    }

    private fun download(u: String): InputStream = URL(u).openStream()

    /** Unpacks a .tar.gz or .tar.xz into [root]; the format is read from the first byte, not the file name. */
    private fun unpack(input: InputStream, root: File): Int {
        val raw = BufferedInputStream(input)
        raw.mark(1)
        val first = raw.read()
        raw.reset()
        val dec: InputStream = if (first == 0xFD) XZCompressorInputStream(raw) else GzipCompressorInputStream(raw)
        var n = 0
        TarArchiveInputStream(dec).use { tar ->
            while (true) {
                val e = tar.nextTarEntry ?: break
                val name = e.name.removePrefix("./").trimStart('/')
                if (name.isEmpty()) continue
                val f = File(root, name)
                if (!f.canonicalPath.startsWith(root.canonicalPath)) continue
                when {
                    e.isDirectory -> f.mkdirs()
                    e.isSymbolicLink -> { f.parentFile?.mkdirs(); f.delete(); Files.createSymbolicLink(f.toPath(), File(e.linkName).toPath()) }
                    e.isLink -> {
                        // Hard link: Android app storage may refuse link(2), so copy the already-extracted target.
                        val src = File(root, e.linkName.removePrefix("./").trimStart('/'))
                        if (src.isFile) {
                            f.parentFile?.mkdirs(); f.delete(); src.copyTo(f, overwrite = true)
                            if (src.canExecute()) f.setExecutable(true, false)
                        }
                    }
                    e.isFile -> { f.parentFile?.mkdirs(); FileOutputStream(f).use { tar.copyTo(it) }
                        if (e.mode and 73 != 0) f.setExecutable(true, false) }
                }
                if (e.isDirectory) { f.setExecutable(true, false); f.setReadable(true, false); f.setWritable(true, true) }
                if (++n % 2000 == 0) say("  $n entries")
            }
        }
        return n
    }

    /** Guest needs working DNS; many rootfs images ship resolv.conf as a dangling symlink. */
    private fun writeNetConfig(root: File) {
        File(root, "etc").mkdirs()
        val rc = File(root, "etc/resolv.conf"); rc.delete()
        rc.writeText("nameserver 1.1.1.1\nnameserver 8.8.8.8\n")
        val aptd = File(root, "etc/apt/apt.conf.d")
        if (aptd.isDirectory) File(aptd, "99box").writeText("APT::Sandbox::User \"root\";\n")
        val h = File(root, "etc/hosts")
        if (!h.exists()) h.writeText("127.0.0.1 localhost\n::1 localhost ip6-localhost\n")
    }

    private fun run(c: String, quiet: Boolean = false) {
        val proot = Guest.proot(this)
        if (!proot.exists()) { say("libproot.so missing from APK"); return }
        if (!File(rootfs, "bin").exists() && !File(rootfs, "usr").exists()) { say("Install an image first"); return }
        val vArgs = if (state.verbose) listOf("-v", "1") else emptyList()
        val pb = Guest.process(this, c, vArgs)
        val p = pb.start()
        p.outputStream.close() // no terminal to type into: commands reading stdin get EOF instead of hanging
        p.inputStream.bufferedReader().forEachLine { if (!quiet) say(it) }
        val code = p.waitFor()
        if (!quiet) say("exit $code")
    }

    private fun bench() {
        val n = 200000
        fun t(c: String): Long { val a = System.nanoTime(); run(c, true); return System.nanoTime() - a }
        say("Benchmarking proot (takes a few seconds)...")
        val base = t("dd if=/dev/zero of=/dev/null bs=1 count=1 2>/dev/null")
        val big = t("dd if=/dev/zero of=/dev/null bs=1 count=$n 2>/dev/null")
        val per = (big - base) / (2L * (n - 1))
        say("proot: $per ns per syscall (startup ${base / 1000000} ms, total ${big / 1000000} ms)")
    }

    private fun bench2() {
        say("Path benchmark (about 30 s)...")
        val f = File(cacheDir, "statprobe"); f.writeText("x")
        say("native stat(): ${nativeStat(f.path, 200000)} ns/call")
        fun t(c: String): Long { val a = System.nanoTime(); run(c, true); return System.nanoTime() - a }
        run("rm -rf /tmp/t; mkdir -p /tmp/t/full /tmp/t/empty", true)
        val create = t("cd /tmp/t/full && seq 1 5000 | xargs touch")
        say("proot create file: ${create / 5000} ns per file (incl. touch startup)")
        val loop = "for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do ls -l /tmp/t/DIR >/dev/null; done"
        val full = t(loop.replace("DIR", "full"))
        val empty = t(loop.replace("DIR", "empty"))
        say("proot ls -l: ${(full - empty) / (20L * 5000)} ns per entry (upper bound, includes ls own work)")
    }

    private fun bench3() {
        val bin = File(applicationInfo.nativeLibraryDir, "libbench.so")
        if (!bin.exists()) { say("libbench.so missing from APK (CI step failed?)"); return }
        val f = File(rootfs, "tmp/benchfile")
        f.parentFile?.mkdirs(); f.writeText("x")
        say("--- native (same file, no proot) ---")
        val p = ProcessBuilder(bin.path, f.path, "20000").redirectErrorStream(true).start()
        p.inputStream.bufferedReader().forEachLine { say(it) }
        p.waitFor()
        say("--- inside proot ---")
        run("/nb/libbench.so /tmp/benchfile 20000")
    }
}
