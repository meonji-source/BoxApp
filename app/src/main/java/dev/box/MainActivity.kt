package dev.box

import android.app.Activity
import android.app.AlertDialog
import android.content.Intent
import android.content.res.Configuration
import android.graphics.Color
import android.graphics.Typeface
import android.net.Uri
import android.os.Bundle
import android.view.Gravity
import android.view.View
import android.widget.*
import dev.box.Ui.add
import dev.box.Ui.button
import dev.box.Ui.card
import dev.box.Ui.dp
import dev.box.Ui.field
import dev.box.Ui.rounded
import dev.box.Ui.row
import dev.box.Ui.text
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

class MainActivity : Activity() {
    external fun probe(): String
    external fun probe2(): String
    external fun nativeStat(p: String, n: Int): Long
    companion object { init { System.loadLibrary("probe") } }

    private lateinit var log: TextView
    private lateinit var logScroll: ScrollView
    private lateinit var status: TextView
    private lateinit var progress: ProgressBar
    private lateinit var body: LinearLayout
    private lateinit var controls: ScrollView
    private lateinit var console: LinearLayout
    private val actions = mutableListOf<View>()   // disabled while something is running
    private var busy = false
    private var verbose: CheckBox? = null
    private val rootfs get() = Guest.rootfs(this)

    private fun say(s: String) = runOnUiThread {
        log.append(s + "\n")
        logScroll.post { logScroll.scrollTo(0, log.height) }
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
        actions.forEach { it.isEnabled = !busy; it.alpha = if (busy) 0.45f else 1f }
        progress.visibility = if (busy) View.VISIBLE else View.INVISIBLE
        if (label != null) status.text = label else refreshStatus()
    }

    private fun installed() = listOf("bin", "usr").any { Files.exists(File(rootfs, it).toPath(), LinkOption.NOFOLLOW_LINKS) }
    private fun alpine() = File(rootfs, "etc/alpine-release").exists()

    private fun refreshStatus() {
        status.text = if (!installed()) "No system installed. Start with step 1." else {
            val name = runCatching {
                File(rootfs, "etc/os-release").readLines().first { it.startsWith("PRETTY_NAME=") }.substringAfter('=').trim('"')
            }.getOrDefault("Linux")
            val gpu = if (File(rootfs, "opt/turnip/icd.json").exists()) "GPU driver installed" else "no GPU driver"
            "$name  \u2022  $gpu"
        }
    }

    private fun toast(s: String) = Toast.makeText(this, s, Toast.LENGTH_SHORT).show()

    override fun onCreate(b: Bundle?) {
        super.onCreate(b)
        window.statusBarColor = Ui.HEADER
        setContentView(buildUi())
        applyOrientation()
        task("Checking install...") { RootfsDirs.recover(rootfs) }
    }

    private fun buildUi(): View {
        fun act(label: String, primary: Boolean = false, f: () -> Unit) = button(label, primary, f).also { actions.add(it) }

        status = text("", 13f, Color.parseColor("#B8C0DA"))
        progress = ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal).apply {
            isIndeterminate = true; visibility = View.INVISIBLE
        }
        val header = Ui.column(this).apply {
            setBackgroundColor(Ui.HEADER); setPadding(dp(20), dp(14), dp(20), dp(4))
            add(text("Box", 24f, Color.WHITE, bold = true), 0)
            add(status, 0)
            add(progress, 4)
        }

        val url = field("Image URL (.tar.gz or .tar.xz, arm64)")
        val cmd = field("Command", "uname -a; id; ls /")
        cmd.typeface = Typeface.MONOSPACE
        fun typedUrl(): String? = url.text.toString().trim().ifEmpty { toast("Enter a URL first"); null }

        val system = card("1. Linux system", "Pick a preset or paste your own link.") {
            add(row(button("Alpine (small)") { url.setText(ALPINE_URL) }, button("Debian (for GPU)") { url.setText(DEBIAN_URL) }))
            add(url, 8)
            add(act("Download and install", primary = true) {
                val u = typedUrl() ?: return@act
                val go = { task("Installing system...") { install(u) } }
                if (!installed()) go()
                else AlertDialog.Builder(this@MainActivity).setTitle("Replace the current system?")
                    .setMessage("Everything inside it is deleted once the new one has installed.")
                    .setPositiveButton("Replace") { _, _ -> go() }.setNegativeButton("Cancel", null).show()
            }, 8)
        }

        val gpu = card("2. GPU driver (optional)", "Get the musl file for Alpine or the glibc file for Debian, then choose it here.") {
            add(row(button("Open download page") { openDriverPage() }, act("Choose downloaded file", primary = true) { pickAddon() }))
            add(act("Test the GPU (Alpine, after GPU packages)") { task("Testing the GPU...") { gpuTest() } }, 8)
            add(act("Install from the URL in step 1 instead") {
                val u = typedUrl() ?: return@act
                task("Installing add-on...") { requireSystem(); install(u, wipe = false) }
            }, 8)
        }

        val run = card("3. Run a command", "Runs as root inside the system. There is no keyboard input once it starts.") {
            add(row(
                button("System info") { cmd.setText("uname -a; id; cat /etc/os-release") },
                button("GPU packages") {
                    cmd.setText(if (alpine()) "apk add vulkan-loader vulkan-tools libstdc++ zstd-libs expat zlib spirv-tools mesa-egl mesa-gles mesa-dri-gallium"
                        else "apt-get update && apt-get install -y libzstd1 libexpat1 zlib1g libvulkan1 vulkan-tools")
                },
                button("GPU check") { cmd.setText("vulkaninfo --summary") }))
            add(cmd, 8)
            add(act("Run", primary = true) {
                val c = cmd.text.toString()
                task("Running command...") { say("$ $c"); run(c) }
            }, 8)
        }

        fun show(command: String, fullscreen: Boolean = false) {
            if (!installed() || !alpine()) toast("Install the Alpine system first")
            else if (busy) toast("Still working, please wait")
            else startActivity(Intent(this, WaylandActivity::class.java).putExtra(WaylandActivity.COMMAND, command).putExtra(WaylandActivity.FULLSCREEN, fullscreen))
        }
        val wayland = card("4. Wayland screen (experimental)", "Shows Linux windows full screen. Mouse and keyboard work.") {
            add(act("Install demo programs") { task("Installing demos...") { requireSystem(); run("apk add weston-clients xkeyboard-config coreutils") } })
            add(row(
                button("Moving shapes") { show("weston-simple-shm") },
                button("Flower") { show("weston-flower") },
                // stdbuf makes the program print each line at once; otherwise its output only appears when it exits.
                button("Input test") { show("stdbuf -oL weston-eventdemo") }), 8)
            // GPU: needs the Turnip driver (step 2) built with Wayland support, plus the GPU packages.
            // MESA_VK_WSI_DEBUG=sw makes Vulkan copy each finished frame into shared memory, which the compositor accepts.
            add(act("Install GPU demo (vkcube)") { task("Installing...") { requireSystem(); run("apk add vulkan-loader vulkan-tools wayland-libs-client wayland-libs-egl libdrm weston-clients mesa-egl mesa-gles mesa-dri-gallium libstdc++ zstd-libs expat zlib spirv-tools") } }, 8)
            add(row(
                button("GPU cube (Vulkan)") { show("MESA_VK_WSI_DEBUG=sw vkcube --wsi wayland") },
                // OpenGL goes through Zink (OpenGL on top of Vulkan); needs the "GPU packages" from step 2.
                button("OpenGL triangle (Zink)") {
                    // Needs mesa-zink-musl-aarch64.tar.gz from the same download page, added with "Choose downloaded file" in step 2.
                    if (!File(rootfs, "opt/mesa/lib/libEGL.so.1").exists()) toast("Add mesa-zink-musl-aarch64.tar.gz in step 2 first")
                    else show("LD_LIBRARY_PATH=/opt/mesa/lib LIBGL_DRIVERS_PATH=/opt/mesa/lib/dri LIBGL_KOPPER_DRI2=1 " +
                        "MESA_LOADER_DRIVER_OVERRIDE=zink MESA_VK_WSI_DEBUG=sw LD_PRELOAD=/nb/libgputest_sigdump.so weston-simple-egl")
                }), 8)
            // A whole desktop (labwc, drawn in software) running inside the Wayland screen, with a terminal (foot).
            add(act("Install desktop (labwc + terminal)") { task("Installing desktop...") { requireSystem(); run("apk add labwc foot xkeyboard-config font-dejavu") } }, 8)
            add(button("Start desktop") {
                show("WLR_BACKENDS=wayland WLR_RENDERER=pixman WLR_NO_HARDWARE_CURSORS=1 LIBSEAT_BACKEND=noop labwc -s foot", fullscreen = true)
            }, 8)
            add(button("Run the command from step 3 on this screen") { show(cmd.text.toString()) }, 8)
        }

        val tools = Ui.column(this).apply {
            visibility = View.GONE
            verbose = CheckBox(context).apply { text = "Verbose proot (-v 1): shows why it fails"; setTextColor(Ui.INK) }
            add(verbose!!, 8)
            add(act("Probe device") { task("Probing...") { say(probe()) } }, 8)
            add(act("Seccomp trap speed") { task("Probing...") { say(probe2()) } }, 8)
            add(act("Benchmark proot syscalls") { task("Benchmarking...") { requireSystem(); bench() } }, 8)
            add(act("Benchmark native vs proot") { task("Benchmarking...") { requireSystem(); bench3() } }, 8)
        }
        val diagnostics = card("Diagnostics", "Device probes, benchmarks and verbose logging.") {
            add(button("Show / hide") { tools.visibility = if (tools.visibility == View.GONE) View.VISIBLE else View.GONE })
            add(tools, 0)
        }

        val cards = Ui.column(this).apply {
            setPadding(dp(12), 0, dp(12), dp(12))
            isFocusableInTouchMode = true   // keeps the keyboard closed on launch
            add(system, 12); add(gpu, 12); add(run, 12); add(wayland, 12); add(diagnostics, 12)
        }
        controls = ScrollView(this).apply { addView(cards) }

        log = text("", 12f, Ui.CONSOLE_INK).apply { typeface = Typeface.MONOSPACE; setTextIsSelectable(true) }
        logScroll = ScrollView(this).apply { addView(log) }
        val bar = LinearLayout(this).apply {
            gravity = Gravity.CENTER_VERTICAL
            addView(text("Output", 15f, Color.WHITE, bold = true), LinearLayout.LayoutParams(0, -2, 1f))
            addView(button("Copy") {
                val cm = getSystemService(CLIPBOARD_SERVICE) as android.content.ClipboardManager
                cm.setPrimaryClip(android.content.ClipData.newPlainText("box", log.text))
                toast("Copied")
            })
            addView(button("Clear") { log.text = "" }, LinearLayout.LayoutParams(-2, -2).apply { marginStart = dp(8) })
        }
        console = Ui.column(this).apply {
            background = rounded(Ui.CONSOLE)
            setPadding(dp(14), dp(8), dp(14), dp(10))
            add(bar, 0)
            addView(logScroll, LinearLayout.LayoutParams(-1, 0, 1f).apply { topMargin = dp(8) })
        }

        body = LinearLayout(this).apply { addView(controls); addView(console) }
        return Ui.column(this).apply {
            setBackgroundColor(Ui.PAGE)
            add(header, 0)
            addView(body, LinearLayout.LayoutParams(-1, 0, 1f))
        }
    }

    /** Wide screens: controls left, output right. Narrow screens: output underneath. */
    private fun applyOrientation() {
        val wide = resources.configuration.screenWidthDp >= 720
        body.orientation = if (wide) LinearLayout.HORIZONTAL else LinearLayout.VERTICAL
        fun size(weight: Float) = if (wide) LinearLayout.LayoutParams(0, -1, weight) else LinearLayout.LayoutParams(-1, 0, weight)
        controls.layoutParams = size(if (wide) 1f else 1.4f)
        console.layoutParams = size(if (wide) 1.2f else 1f).apply { setMargins(if (wide) 0 else dp(12), dp(12), dp(12), dp(12)) }
    }

    // The manifest handles rotation here, so output and running jobs stay on screen.
    override fun onConfigurationChanged(c: Configuration) {
        super.onConfigurationChanged(c)
        applyOrientation()
    }

    private fun openDriverPage() {
        runCatching { startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(DRIVER_PAGE))) }
            .onFailure { say("No browser found. Open $DRIVER_PAGE") }
    }

    private fun pickAddon() {
        val i = Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*")
        runCatching { startActivityForResult(i, PICK_ADDON) }.onFailure { say("No file picker found on this device") }
    }

    override fun onActivityResult(request: Int, result: Int, data: Intent?) {
        super.onActivityResult(request, result, data)
        val uri = data?.data ?: return
        if (request != PICK_ADDON || result != RESULT_OK) return
        task("Installing add-on...") {
            requireSystem()
            say("Installing the chosen file")
            val input = contentResolver.openInputStream(uri) ?: throw IOException("Cannot open the chosen file")
            say("Installed ${unpack(input, rootfs)} entries.")
        }
    }

    /** Runs the bundled test programs inside the system. They are built for Alpine (musl). */
    private fun gpuTest() {
        requireSystem()
        if (!alpine()) throw IOException("The GPU tests need the Alpine system.")
        if (!File(rootfs, "opt/turnip/icd.json").exists()) throw IOException("Install the GPU driver first (step 2).")
        say("--- Vulkan compute ---")
        run("/nb/libgputest_vk.so")
        say("--- OpenGL through Zink ---")
        run("MESA_LOADER_DRIVER_OVERRIDE=zink GALLIUM_DRIVER=zink /nb/libgputest_gl.so")
    }

    private fun requireSystem() {
        if (!installed()) throw IOException("Install a Linux system first (step 1).")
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
        val vArgs = if (verbose?.isChecked == true) listOf("-v", "1") else emptyList()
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
