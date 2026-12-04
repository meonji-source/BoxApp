package dev.box

import android.content.Context
import android.os.Handler
import android.os.Looper
import android.os.ParcelFileDescriptor
import android.system.Os
import android.system.OsConstants
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import java.io.File
import java.io.FileInputStream
import java.io.FileOutputStream
import java.io.IOException
import java.nio.file.Files
import java.nio.file.LinkOption
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicBoolean

/** The native pseudo-terminal helper (pty.c). */
object Pty {
    init { System.loadLibrary("boxpty") }
    @JvmStatic external fun nativeOpen(argv: Array<String>, envp: Array<String>, cwd: String, rows: Int, cols: Int): IntArray?
    @JvmStatic external fun nativeResize(fd: Int, rows: Int, cols: Int)
    @JvmStatic external fun nativeWait(pid: Int): Int
}

/**
 * One interactive shell inside the installed system, on a real pty. It lives as long as the activity, so the
 * terminal keeps its scrollback and running programs when you switch tabs.
 */
class TerminalSession(private val ctx: Context) {
    private val ui = Handler(Looper.getMainLooper())
    private val io = Executors.newSingleThreadExecutor()
    private val dirty = AtomicBoolean(false)
    private var pfd: ParcelFileDescriptor? = null
    private var out: FileOutputStream? = null
    private var pid = -1
    private var cols = 80
    private var rows = 24

    val emu = TerminalEmulator(80, 24) { reply -> send(reply) }

    /** Bumped whenever the screen changed; the view reads it to redraw. */
    var version by mutableIntStateOf(0); private set
    var running by mutableStateOf(false); private set
    var scrollOffset by mutableIntStateOf(0); private set

    private fun bump() {
        if (dirty.compareAndSet(false, true)) ui.postDelayed({ dirty.set(false); version++ }, 16)
    }

    fun print(text: String) { emu.feedText(text.replace("\r\n", "\n").replace("\n", "\r\n")); bump() }

    /** Starts the shell if it is not running. Returns false (and says why on the screen) if it cannot. */
    fun start(): Boolean {
        if (running) return true
        val root = Guest.rootfs(ctx)
        // NOFOLLOW: on Alpine bin/sh is an absolute symlink (/bin/busybox) that only resolves inside the guest.
        if (!Files.exists(File(root, "bin/sh").toPath(), LinkOption.NOFOLLOW_LINKS)) { print("No system installed. Install one from Setup first.\n"); return false }
        val (argv, env) = Guest.shell(ctx)
        val r = try { Pty.nativeOpen(argv.toTypedArray(), env.toTypedArray(), "/", rows, cols) } catch (e: Throwable) { null }
        if (r == null) { print("Could not open a terminal on this device.\n"); return false }
        val p = ParcelFileDescriptor.adoptFd(r[0])
        pfd = p; out = FileOutputStream(p.fileDescriptor); pid = r[1]
        running = true
        scrollOffset = 0
        val myPid = r[1]
        Thread({
            val buf = ByteArray(8192)
            try {
                val input = FileInputStream(p.fileDescriptor)
                while (true) {
                    val n = input.read(buf)
                    if (n < 0) break
                    emu.feed(buf, 0, n)
                    bump()
                }
            } catch (_: IOException) { }
            val code = Pty.nativeWait(myPid)
            emu.feedText("\r\n[Process completed ($code). Press Enter to start a new shell.]\r\n")
            ui.post { if (pid == myPid) { running = false; version++ }; try { p.close() } catch (_: IOException) { } }
        }, "pty-reader").start()
        return true
    }

    fun send(s: String) { if (s.isNotEmpty()) send(s.toByteArray(Charsets.UTF_8)) }

    fun send(b: ByteArray) {
        if (scrollOffset != 0) { scrollOffset = 0 }
        io.execute { try { out?.write(b); out?.flush() } catch (_: IOException) { } }
    }

    /** Types a command into the shell, as if you had typed it and pressed Enter. */
    fun run(command: String) {
        if (!start()) return
        send(command + "\r")
    }

    fun resize(newCols: Int, newRows: Int) {
        if (newCols == cols && newRows == rows) return
        cols = newCols; rows = newRows
        emu.resize(cols, rows)
        val p = pfd
        if (running && p != null) try { Pty.nativeResize(p.fd, rows, cols) } catch (_: Throwable) { }
        scrollOffset = scrollOffset.coerceIn(0, emu.maxOffset())
        version++
    }

    fun scrollBy(lines: Int) {
        scrollOffset = (scrollOffset + lines).coerceIn(0, emu.maxOffset())
        version++
    }

    fun text(): String = emu.text()

    fun stop() {
        val p = pid
        if (running && p > 0) try { Os.kill(p, OsConstants.SIGHUP) } catch (_: Exception) { }
    }
}
