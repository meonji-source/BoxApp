package dev.box

import android.app.Activity
import android.os.Bundle
import android.text.method.ScrollingMovementMethod
import android.widget.*
import org.apache.commons.compress.archivers.tar.TarArchiveInputStream
import org.apache.commons.compress.compressors.gzip.GzipCompressorInputStream
import org.apache.commons.compress.compressors.xz.XZCompressorInputStream
import java.io.*
import java.net.URL
import java.nio.file.Files
import java.nio.file.LinkOption

class MainActivity : Activity() {
    external fun probe(): String
    external fun probe2(): String
    external fun nativeStat(p: String, n: Int): Long
    companion object { init { System.loadLibrary("probe") } }

    private lateinit var log: TextView
    private var verbose: CheckBox? = null
    private val rootfs get() = File(filesDir, "rootfs")
    private fun say(s: String) = runOnUiThread { log.append(s + "\n") }
    private fun bg(f: () -> Unit) = Thread { try { f() } catch (e: Throwable) { say("ERROR: $e") } }.start()

    override fun onCreate(b: Bundle?) {
        super.onCreate(b)
        val url = EditText(this).apply { hint = "Rootfs image URL (.tar.gz / .tar.xz, arm64)" }
        val cmd = EditText(this).apply { hint = "Command"; setText("uname -a; id; ls /") }
        val vbox = CheckBox(this).apply { text = "Verbose proot (-v 1): shows why it fails" }
        verbose = vbox
        log = TextView(this).apply { movementMethod = ScrollingMovementMethod(); textSize = 12f; typeface = android.graphics.Typeface.MONOSPACE }
        fun btn(t: String, f: () -> Unit) = Button(this).apply { text = t; setOnClickListener { f() } }
        val col = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL; setPadding(24, 48, 24, 24)
            addView(url); addView(cmd); addView(vbox)
            addView(btn("Copy output") {
                val cm = getSystemService(CLIPBOARD_SERVICE) as android.content.ClipboardManager
                cm.setPrimaryClip(android.content.ClipData.newPlainText("box", log.text))
                Toast.makeText(this@MainActivity, "Copied", Toast.LENGTH_SHORT).show() })
            addView(btn("Clear output") { log.text = "" })
            addView(btn("1. Probe device") { bg { say(probe()) } })
            addView(btn("1b. Probe v2: seccomp trap speed") { bg { say(probe2()) } })
            addView(btn("1c. Benchmark proot syscalls") { bg { bench() } })
            addView(btn("1e. Benchmark native vs proot (C)") { bg { bench3() } })
            addView(btn("2. Download + install image") { bg { install(url.text.toString().trim()) } })
            addView(btn("2b. Install add-on tarball (URL above)") { bg { install(url.text.toString().trim(), wipe = false) } })
            addView(btn("3. Run command") { bg { run(cmd.text.toString()) } })
            addView(ScrollView(this@MainActivity).apply { addView(log) }, LinearLayout.LayoutParams(-1, 0, 1f))
        }
        setContentView(col)
        bg { RootfsDirs.recover(rootfs) }
    }

    /** wipe=true: fresh rootfs, swapped in only after it unpacks fully. wipe=false: unpack an add-on tarball (e.g. GPU driver) over the existing rootfs. */
    private fun install(u: String, wipe: Boolean = true) {
        say("Downloading $u")
        var n = 0
        if (wipe) {
            RootfsDirs.replace(rootfs) { dir ->
                n = unpack(u, dir)
                // Guards against e.g. an add-on URL left in the box, which would replace the whole system.
                if (listOf("bin", "usr").none { Files.exists(File(dir, it).toPath(), LinkOption.NOFOLLOW_LINKS) })
                    throw IOException("Not a rootfs image (no bin/ or usr/). Existing install kept.")
                writeNetConfig(dir)
            }
        } else {
            rootfs.mkdirs()
            n = unpack(u, rootfs)
        }
        say("Installed $n entries.")
    }

    private fun unpack(u: String, root: File): Int {
        val raw = BufferedInputStream(URL(u).openStream())
        val dec: InputStream = if (u.endsWith("xz")) XZCompressorInputStream(raw) else GzipCompressorInputStream(raw)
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
        val proot = File(applicationInfo.nativeLibraryDir, "libproot.so")
        if (!proot.exists()) { say("libproot.so missing from APK"); return }
        if (!File(rootfs, "bin").exists() && !File(rootfs, "usr").exists()) { say("Install an image first"); return }
        val tmp = File(cacheDir, "proot").apply { mkdirs() }
        val icd = File(rootfs, "opt/turnip/icd.json")
        val gpuEnv = if (icd.exists()) arrayOf("VK_ICD_FILENAMES=/opt/turnip/icd.json") else emptyArray<String>()
        val vArgs = if (verbose?.isChecked == true) arrayOf("-v", "1") else emptyArray<String>()
        val pb = ProcessBuilder(proot.path, *vArgs, "--link2symlink", "-0", "-r", rootfs.path, "-w", "/root",
            "-b", "/dev", "-b", "/proc", "-b", "/sys", "-b", "${applicationInfo.nativeLibraryDir}:/nb",
            "/usr/bin/env", "-i", "HOME=/root", "TERM=xterm", "PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin",
            *gpuEnv, "/bin/sh", "-c", c).redirectErrorStream(true)
        pb.environment()["PROOT_TMP_DIR"] = tmp.path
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
