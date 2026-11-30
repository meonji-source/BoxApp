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

class MainActivity : Activity() {
    external fun probe(): String
    external fun probe2(): String
    companion object { init { System.loadLibrary("probe") } }

    private lateinit var log: TextView
    private val rootfs get() = File(filesDir, "rootfs")
    private fun say(s: String) = runOnUiThread { log.append(s + "\n") }
    private fun bg(f: () -> Unit) = Thread { try { f() } catch (e: Throwable) { say("ERROR: $e") } }.start()

    override fun onCreate(b: Bundle?) {
        super.onCreate(b)
        val url = EditText(this).apply { hint = "Rootfs image URL (.tar.gz / .tar.xz, arm64)" }
        val cmd = EditText(this).apply { hint = "Command"; setText("uname -a; id; ls /") }
        log = TextView(this).apply { movementMethod = ScrollingMovementMethod(); textSize = 12f; typeface = android.graphics.Typeface.MONOSPACE }
        fun btn(t: String, f: () -> Unit) = Button(this).apply { text = t; setOnClickListener { f() } }
        val col = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL; setPadding(24, 48, 24, 24)
            addView(url); addView(cmd)
            addView(btn("1. Probe device") { bg { say(probe()) } })
            addView(btn("1b. Probe v2: seccomp trap speed") { bg { say(probe2()) } })
            addView(btn("1c. Benchmark proot syscalls") { bg { run("s=$(date +%s%N); dd if=/dev/zero of=/dev/null bs=1 count=200000 2>/dev/null; e=$(date +%s%N); echo proot: $(( (e-s)/400000 )) ns per syscall") } })
            addView(btn("2. Download + install image") { bg { install(url.text.toString().trim()) } })
            addView(btn("3. Run command") { bg { run(cmd.text.toString()) } })
            addView(ScrollView(this@MainActivity).apply { addView(log) }, LinearLayout.LayoutParams(-1, 0, 1f))
        }
        setContentView(col)
    }

    private fun install(u: String) {
        say("Downloading $u")
        rootfs.deleteRecursively(); rootfs.mkdirs()
        val raw = BufferedInputStream(URL(u).openStream())
        val dec: InputStream = if (u.endsWith("xz")) XZCompressorInputStream(raw) else GzipCompressorInputStream(raw)
        var n = 0
        TarArchiveInputStream(dec).use { tar ->
            while (true) {
                val e = tar.nextTarEntry ?: break
                val name = e.name.removePrefix("./").trimStart('/')
                if (name.isEmpty()) continue
                val f = File(rootfs, name)
                if (!f.canonicalPath.startsWith(rootfs.canonicalPath)) continue
                when {
                    e.isDirectory -> f.mkdirs()
                    e.isSymbolicLink -> { f.parentFile?.mkdirs(); f.delete(); Files.createSymbolicLink(f.toPath(), File(e.linkName).toPath()) }
                    e.isLink -> {}
                    e.isFile -> { f.parentFile?.mkdirs(); FileOutputStream(f).use { tar.copyTo(it) }
                        if (e.mode and 73 != 0) f.setExecutable(true, false) }
                }
                if (e.isDirectory) { f.setExecutable(true, false); f.setReadable(true, false); f.setWritable(true, true) }
                if (++n % 2000 == 0) say("  $n entries")
            }
        }
        say("Installed $n entries.")
    }

    private fun run(c: String) {
        val proot = File(applicationInfo.nativeLibraryDir, "libproot.so")
        if (!proot.exists()) { say("libproot.so missing from APK"); return }
        if (!File(rootfs, "bin").exists() && !File(rootfs, "usr").exists()) { say("Install an image first"); return }
        val tmp = File(cacheDir, "proot").apply { mkdirs() }
        val pb = ProcessBuilder(proot.path, "--link2symlink", "-0", "-r", rootfs.path, "-w", "/root",
            "-b", "/dev", "-b", "/proc", "-b", "/sys",
            "/usr/bin/env", "-i", "HOME=/root", "TERM=xterm", "PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin",
            "/bin/sh", "-c", c).redirectErrorStream(true)
        pb.environment()["PROOT_TMP_DIR"] = tmp.path
        val p = pb.start()
        p.inputStream.bufferedReader().forEachLine { say(it) }
        say("exit ${p.waitFor()}")
    }
}
