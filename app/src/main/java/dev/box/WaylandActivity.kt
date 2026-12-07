package dev.box

import android.app.Activity
import android.graphics.Color
import android.os.Build
import android.os.Bundle
import android.os.SystemClock
import android.view.Gravity
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.view.WindowInsets
import android.view.WindowInsetsController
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
        /** Programs are told the screen is SCALE times smaller than the pixels Box draws (1 = ordinary desktop). */
        const val SCALE = 1
        /** Box draws RENDER_DIVISOR times fewer pixels each way than the panel has; Android enlarges the picture. */
        const val RENDER_DIVISOR = 2
        /** Pin the screen while the desktop runs, so Android keeps Alt+Tab, the Meta key and the system gestures out of it. */
        const val PIN_SCREEN = true
        /** Two Back presses this close together leave the desktop; a single Back is passed to it as Escape. */
        private const val DOUBLE_BACK_MS = 700L
        const val FULLSCREEN = "fullscreen"   // the one program is a desktop and should fill the screen
        private const val RUNTIME_DIR = "/tmp/box-wayland"   // as seen inside the system
        init { System.loadLibrary("boxwl") }

        @JvmStatic private external fun nativeStart(surface: Surface, socket: String, xkbRoot: String, width: Int, height: Int, scale: Int, fullscreen: Boolean): Long
        @JvmStatic private external fun nativeStop(handle: Long)
        @JvmStatic private external fun nativeRenderer(handle: Long): Boolean
        @JvmStatic private external fun nativeMotion(handle: Long, x: Float, y: Float)
        @JvmStatic private external fun nativeButton(handle: Long, code: Int, pressed: Boolean)
        @JvmStatic private external fun nativeAxis(handle: Long, dx: Float, dy: Float)
        @JvmStatic private external fun nativeKey(handle: Long, code: Int, pressed: Boolean)

        // Linux button codes, and the Android button each one stands for.
        private val BUTTONS = listOf(
            MotionEvent.BUTTON_PRIMARY to 0x110, MotionEvent.BUTTON_SECONDARY to 0x111, MotionEvent.BUTTON_TERTIARY to 0x112,
            MotionEvent.BUTTON_BACK to 0x116, MotionEvent.BUTTON_FORWARD to 0x115)
        private const val SCROLL_PIXELS = 15f   // per mouse wheel notch
        // Keys Android keeps for itself.
        private val SYSTEM_KEYS = setOf(KeyEvent.KEYCODE_BACK, KeyEvent.KEYCODE_HOME, KeyEvent.KEYCODE_APP_SWITCH,
            KeyEvent.KEYCODE_POWER, KeyEvent.KEYCODE_SLEEP, KeyEvent.KEYCODE_WAKEUP, KeyEvent.KEYCODE_VOLUME_UP,
            KeyEvent.KEYCODE_VOLUME_DOWN, KeyEvent.KEYCODE_VOLUME_MUTE, KeyEvent.KEYCODE_BRIGHTNESS_UP, KeyEvent.KEYCODE_BRIGHTNESS_DOWN)
    }

    private var compositor = 0L
    private var scaleX = 1f   // screen pixels to compositor pixels
    private var scaleY = 1f
    private var heldButtons = 0
    private var fingerDown = false
    private var client: Process? = null
    private var lastBack = 0L
    private lateinit var messages: TextView
    private lateinit var inputInfo: TextView
    private val lines = ArrayDeque<String>()

    override fun onCreate(b: Bundle?) {
        super.onCreate(b)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        if (Build.VERSION.SDK_INT >= 28) window.attributes = window.attributes.apply {
            layoutInDisplayCutoutMode = if (Build.VERSION.SDK_INT >= 30) WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS
                else WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES
        }
        hideSystemBars()
        val screen = SurfaceView(this).apply { holder.addCallback(this@WaylandActivity) }
        messages = TextView(this).apply { setTextColor(Color.WHITE); textSize = 12f; setPadding(dp(12), dp(8), dp(12), dp(8)) }
        inputInfo = TextView(this).apply {
            setTextColor(Color.parseColor("#9FE8A8")); textSize = 12f; typeface = android.graphics.Typeface.MONOSPACE
            setPadding(dp(12), dp(8), dp(12), dp(8)); text = "Input: move the mouse or press a key"
        }
        setContentView(FrameLayout(this).apply {
            addView(screen)
            addView(inputInfo, FrameLayout.LayoutParams(-1, -2, Gravity.TOP))
            addView(messages, FrameLayout.LayoutParams(-1, -2, Gravity.BOTTOM))
        })
        say("Back is sent to the desktop as Esc; press Back twice quickly to close. Mouse and keyboard work; a finger acts as a left-click.")
    }

    /** Full-screen without the status or navigation bar; a swipe from the edge shows them for a moment only. */
    private fun hideSystemBars() {
        window.decorView   // creates the decor view; the insets controller does not exist before it
        if (Build.VERSION.SDK_INT >= 30) {
            // Never let a failure here take the app down: the bars are cosmetic.
            runCatching {
                window.setDecorFitsSystemWindows(false)
                window.insetsController?.let {
                    it.hide(WindowInsets.Type.systemBars())
                    it.systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
                }
            }
        } else {
            @Suppress("DEPRECATION")
            window.decorView.systemUiVisibility = View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY or View.SYSTEM_UI_FLAG_HIDE_NAVIGATION or
                View.SYSTEM_UI_FLAG_FULLSCREEN or View.SYSTEM_UI_FLAG_LAYOUT_STABLE or View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION or
                View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
        }
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) hideSystemBars()
    }

    override fun onResume() {
        super.onResume()
        hideSystemBars()
        if (PIN_SCREEN) runCatching { startLockTask() }   // Android asks once to confirm; leave with Back twice
    }

    private fun leave() {
        runCatching { stopLockTask() }
        finish()
    }

    private fun say(s: String) = runOnUiThread {
        lines.addLast(s)
        while (lines.size > 8) lines.removeFirst()
        messages.text = lines.joinToString("\n")
    }

    override fun surfaceCreated(holder: SurfaceHolder) {}

    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
        if (compositor != 0L) return
        // Draw fewer pixels than the panel has: the surface is given a smaller fixed size, which makes this callback run again.
        val viewW = window.decorView.width.takeIf { it > 0 } ?: width
        val viewH = window.decorView.height.takeIf { it > 0 } ?: height
        if (RENDER_DIVISOR > 1 && width > viewW / RENDER_DIVISOR + 1) {
            holder.setFixedSize(viewW / RENDER_DIVISOR, viewH / RENDER_DIVISOR)
            return
        }
        val command = intent.getStringExtra(COMMAND) ?: return
        try {
            val xkb = File(Guest.rootfs(this), "usr/share/X11/xkb")
            if (!xkb.isDirectory) throw java.io.IOException("Keyboard layouts are missing. Run \"Install demo programs\" first.")
            val dir = File(Guest.rootfs(this), RUNTIME_DIR.removePrefix("/")).apply { mkdirs() }
            dir.setReadable(false, false); dir.setReadable(true, true)
            // Full resolution, drawn by the GPU. Programs are told the screen is SCALE times smaller (as on a
            // high-density display), so they are sharp if they support that and enlarged if not.
            compositor = nativeStart(holder.surface, File(dir, "wayland-0").path, xkb.path, width, height, SCALE, intent.getBooleanExtra(FULLSCREEN, false))
            // Touch and mouse positions are in panel pixels; the compositor's coordinates are its drawn size divided by SCALE.
            scaleX = (width.toFloat() / SCALE) / viewW
            scaleY = (height.toFloat() / SCALE) / viewH
            val started = compositor
            window.decorView.postDelayed({
                if (compositor == started && started != 0L)
                    say("Screen ${width}x$height, drawn by " + if (nativeRenderer(started)) "the GPU (OpenGL ES)" else "the CPU (OpenGL ES unavailable)")
            }, 700)
            heldButtons = 0
            fingerDown = false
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

    /** What Android delivered, shown at the top so a missing event can be told apart from a client that ignores it. */
    private fun note(s: String) { inputInfo.text = "Input: $s" }

    private fun pointerTo(e: MotionEvent) {
        if (compositor != 0L) nativeMotion(compositor, e.x * scaleX, e.y * scaleY)
        val kind = when (e.getToolType(0)) { MotionEvent.TOOL_TYPE_MOUSE -> "mouse"; MotionEvent.TOOL_TYPE_FINGER -> "finger"; else -> "pen/other" }
        val loc = IntArray(2).also { window.decorView.getLocationOnScreen(it) }
        val dm = resources.displayMetrics
        note("$kind at ${e.x.toInt()},${e.y.toInt()} raw=${e.rawX.toInt()},${e.rawY.toInt()} buttons=${e.buttonState} action=${MotionEvent.actionToString(e.actionMasked)}\n" +
            "view ${window.decorView.width}x${window.decorView.height} at ${loc[0]},${loc[1]}; display ${dm.widthPixels}x${dm.heightPixels}")
    }

    /** Sends press and release events for the mouse buttons that changed since the last event. */
    private fun syncButtons(now: Int) {
        for ((mask, code) in BUTTONS) {
            val was = heldButtons and mask != 0
            val down = now and mask != 0
            if (was != down) nativeButton(compositor, code, down)
        }
        heldButtons = now
    }

    private fun releaseAll() {
        if (compositor == 0L) return
        syncButtons(0)
        if (fingerDown) nativeButton(compositor, 0x110, false)
        fingerDown = false
    }

    override fun onGenericMotionEvent(e: MotionEvent): Boolean {
        if (compositor == 0L || !e.isFromSource(InputDevice.SOURCE_MOUSE)) return super.onGenericMotionEvent(e)
        pointerTo(e)
        when (e.actionMasked) {
            MotionEvent.ACTION_SCROLL -> nativeAxis(compositor,
                e.getAxisValue(MotionEvent.AXIS_HSCROLL) * SCROLL_PIXELS,
                -e.getAxisValue(MotionEvent.AXIS_VSCROLL) * SCROLL_PIXELS)   // Android: positive = up
            else -> syncButtons(e.buttonState)
        }
        return true
    }

    override fun onTouchEvent(e: MotionEvent): Boolean {
        if (compositor == 0L) return super.onTouchEvent(e)
        pointerTo(e)
        if (e.getToolType(0) == MotionEvent.TOOL_TYPE_MOUSE) {
            syncButtons(if (e.actionMasked == MotionEvent.ACTION_UP || e.actionMasked == MotionEvent.ACTION_CANCEL) 0 else e.buttonState)
        } else when (e.actionMasked) {   // finger or pen: a left-click that follows it
            MotionEvent.ACTION_DOWN -> { nativeButton(compositor, 0x110, true); fingerDown = true }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> { if (fingerDown) nativeButton(compositor, 0x110, false); fingerDown = false }
        }
        return true
    }

    override fun dispatchKeyEvent(e: KeyEvent): Boolean {
        if (e.keyCode == KeyEvent.KEYCODE_BACK) {
            // Back (key or gesture) belongs to the desktop as Escape; two quick presses leave.
            if (e.action == KeyEvent.ACTION_UP) {
                val now = SystemClock.uptimeMillis()
                if (compositor == 0L || now - lastBack < DOUBLE_BACK_MS) { leave(); return true }
                lastBack = now
                nativeKey(compositor, 1, true)   // KEY_ESC
                nativeKey(compositor, 1, false)
            }
            return true
        }
        // scanCode is the Linux key code for physical keyboards (0 for on-screen keyboards, handled later).
        note("key ${KeyEvent.keyCodeToString(e.keyCode)} scan=${e.scanCode} ${if (e.action == KeyEvent.ACTION_DOWN) "down" else "up"}" +
            if (e.scanCode == 0) " (no scan code: not forwarded)" else if (e.keyCode in SYSTEM_KEYS) " (kept by Android)" else "")
        if (compositor == 0L || e.scanCode == 0 || e.keyCode in SYSTEM_KEYS) return super.dispatchKeyEvent(e)
        if (e.repeatCount == 0) nativeKey(compositor, e.scanCode, e.action == KeyEvent.ACTION_DOWN)   // clients repeat keys themselves
        return true
    }

    override fun onPause() {
        releaseAll()
        super.onPause()
    }

    override fun onDestroy() {
        runCatching { stopLockTask() }
        super.onDestroy()
    }

    override fun surfaceDestroyed(holder: SurfaceHolder) {
        releaseAll()
        client?.destroy()
        client = null
        nativeStop(compositor)
        compositor = 0L
    }
}
