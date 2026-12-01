package dev.box

import android.app.Activity
import android.graphics.Color
import android.os.Bundle
import android.view.Gravity
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.WindowManager
import android.widget.FrameLayout
import android.widget.TextView
import dev.box.Ui.dp
import java.io.File

/**
 * Full-screen Wayland display. Starts the compositor, runs one client command against it, and stops
 * both when the screen is left.
 */
class WaylandActivity : Activity(), SurfaceHolder.Callback {
    companion object {
        const val COMMAND = "command"
        private const val RUNTIME_DIR = "/tmp/box-wayland"   // as seen inside the system
        init { System.loadLibrary("boxwl") }

        @JvmStatic private external fun nativeStart(surface: Surface, socket: String, width: Int, height: Int): Long
        @JvmStatic private external fun nativeStop(handle: Long)
    }

    private var compositor = 0L
    private var client: Process? = null
    private lateinit var messages: TextView
    private val lines = ArrayDeque<String>()

    override fun onCreate(b: Bundle?) {
        super.onCreate(b)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        val screen = SurfaceView(this).apply { holder.addCallback(this@WaylandActivity) }
        messages = TextView(this).apply { setTextColor(Color.WHITE); textSize = 12f; setPadding(dp(12), dp(8), dp(12), dp(8)) }
        setContentView(FrameLayout(this).apply {
            addView(screen)
            addView(messages, FrameLayout.LayoutParams(-1, -2, Gravity.BOTTOM))
        })
        say("Press Back to close.")
    }

    private fun say(s: String) = runOnUiThread {
        lines.addLast(s)
        while (lines.size > 8) lines.removeFirst()
        messages.text = lines.joinToString("\n")
    }

    override fun surfaceCreated(holder: SurfaceHolder) {}

    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
        if (compositor != 0L) return
        val command = intent.getStringExtra(COMMAND) ?: return
        try {
            val dir = File(Guest.rootfs(this), RUNTIME_DIR.removePrefix("/")).apply { mkdirs() }
            dir.setReadable(false, false); dir.setReadable(true, true)
            // Half resolution: software drawing at the tablet's full size would be slow.
            compositor = nativeStart(holder.surface, File(dir, "wayland-0").path, width / 2, height / 2)
            val process = Guest.process(this, command, listOf("--kill-on-exit"),
                listOf(
    "XDG_RUNTIME_DIR=$RUNTIME_DIR",
    "WAYLAND_DISPLAY=$RUNTIME_DIR/wayland-0",
    "XKB_CONFIG_ROOT=/usr/share/X11/xkb",
    "XKB_DEFAULT_RULES=evdev",
    "XKB_DEFAULT_MODEL=pc105",
    "XKB_DEFAULT_LAYOUT=us"
)).start()
            client = process
            process.outputStream.close()
            Thread {
                runCatching {
                    process.inputStream.bufferedReader().forEachLine { say(it) }
                    say("Program exited with code ${process.waitFor()}")
                }
            }.start()
        } catch (e: Exception) {
            say("ERROR: $e")
        }
    }

    override fun surfaceDestroyed(holder: SurfaceHolder) {
        client?.destroy()
        client = null
        nativeStop(compositor)
        compositor = 0L
    }
}
