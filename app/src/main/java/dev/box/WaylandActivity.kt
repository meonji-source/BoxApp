package dev.box

import android.app.Activity
import android.graphics.Color
import android.os.Bundle
import android.view.Gravity
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.PointerIcon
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
        const val SCALE = 2
        const val FULLSCREEN = "fullscreen"   // the one program is a desktop and should fill the screen
        private const val RUNTIME_DIR = "/tmp/box-wayland"   // as seen inside the system
        init { System.loadLibrary("boxwl") }

        @JvmStatic private external fun nativeStart(surface: Surface, socket: String, xkbRoot: String, width: Int, height: Int, scale: Int, fullscreen: Boolean): Long
        @JvmStatic private external fun nativeStop(handle: Long)
        @JvmStatic private external fun nativeRenderer(handle: Long): Boolean
        @JvmStatic private external fun nativeMotion(handle: Long, x: Float, y: Float)
        @JvmStatic private external fun nativeRelative(handle: Long, dx: Float, dy: Float)
        @JvmStatic private external fun nativeCapture(handle: Long, on: Boolean)
        @JvmStatic private external fun nativeButton(handle: Long, code: Int, pressed: Boolean)
        @JvmStatic private external fun nativeAxis(handle: Long, dx: Float, dy: Float)
        @JvmStatic private external fun nativeKey(handle: Long, code: Int, pressed: Boolean)

        // Linux button codes, and the Android button each one stands for.
        private val BUTTONS = listOf(
            MotionEvent.BUTTON_PRIMARY to 0x110, MotionEvent.BUTTON_SECONDARY to 0x111, MotionEvent.BUTTON_TERTIARY to 0x112,
            MotionEvent.BUTTON_BACK to 0x116, MotionEvent.BUTTON_FORWARD to 0x115)
        private const val SCROLL_PIXELS = 15f   // per mouse wheel notch
        private const val POINTER_SPEED = 1.5f   // captured mouse: counts to screen pixels (Android's own pointer speed does not apply)
        private const val PAD_SWIPE = 0.6f       // captured touchpad: fraction of the screen width for a swipe across the whole pad
        // Ctrl+Alt+G captures and releases the mouse. Not Esc: the desktop uses that itself.
        private const val CAPTURE_KEY = KeyEvent.KEYCODE_G

        /** The desktop currently on screen, so [KeyGrabService] can hand it keys. */
        @Volatile private var current: WaylandActivity? = null

        /**
         * Called by [KeyGrabService] for every key Android is about to act on. True if the desktop used the key,
         * so Android must not (this is how Alt+Tab and the Windows key reach the desktop).
         */
        fun grabKey(e: KeyEvent): Boolean = current?.takeIf { it.hasWindowFocus() }?.handleKey(e) ?: false
        // Keys Android keeps for itself.
        private val SYSTEM_KEYS = setOf(KeyEvent.KEYCODE_BACK, KeyEvent.KEYCODE_HOME, KeyEvent.KEYCODE_APP_SWITCH,
            KeyEvent.KEYCODE_POWER, KeyEvent.KEYCODE_SLEEP, KeyEvent.KEYCODE_WAKEUP, KeyEvent.KEYCODE_VOLUME_UP,
            KeyEvent.KEYCODE_VOLUME_DOWN, KeyEvent.KEYCODE_VOLUME_MUTE, KeyEvent.KEYCODE_BRIGHTNESS_UP, KeyEvent.KEYCODE_BRIGHTNESS_DOWN)
    }

    private var compositor = 0L
    private var scaleX = 1f   // screen pixels to compositor pixels
    private var scaleY = 1f
    private var heldButtons = 0
    private lateinit var screen: SurfaceView
    private var captured = false   // the mouse is captured: Android hides its pointer and sends movement, not positions
    private var captureKeyDown = false
    private var padX = Float.NaN   // last position on a captured touchpad
    private var padY = Float.NaN
    private var fingerDown = false
    private var client: Process? = null
    private lateinit var messages: TextView
    private lateinit var inputInfo: TextView
    private val lines = ArrayDeque<String>()

    override fun onCreate(b: Bundle?) {
        super.onCreate(b)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        screen = SurfaceView(this).apply {
            holder.addCallback(this@WaylandActivity)
            // Pointer capture needs the view to have the focus.
            isFocusable = true; isFocusableInTouchMode = true
            setOnCapturedPointerListener { _, e -> capturedPointer(e); true }
        }
        messages = TextView(this).apply { setTextColor(Color.WHITE); textSize = 12f; setPadding(dp(12), dp(8), dp(12), dp(8)) }
        inputInfo = TextView(this).apply {
            setTextColor(Color.parseColor("#9FE8A8")); textSize = 12f; typeface = android.graphics.Typeface.MONOSPACE
            setPadding(dp(12), dp(8), dp(12), dp(8)); text = "Input: move the mouse or press a key"
        }
        // The desktop draws its own cursor, so Android's would be a second one.
        val noCursor = PointerIcon.getSystemIcon(this, PointerIcon.TYPE_NULL)
        screen.pointerIcon = noCursor
        setContentView(FrameLayout(this).apply {
            pointerIcon = noCursor
            addView(screen)
            addView(inputInfo, FrameLayout.LayoutParams(-1, -2, Gravity.TOP))
            addView(messages, FrameLayout.LayoutParams(-1, -2, Gravity.BOTTOM))
        })
        say("Press Back (or swipe back) to close. Mouse and keyboard work; a finger acts as a left-click.")
        say("Ctrl+Alt+G captures the mouse (for games that need relative motion) and releases it again.")
        if (!KeyGrabService.enabled(this)) say("Alt+Tab and the Windows key stay with Android. To pass them on: Tools > Keyboard capture.")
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
            val xkb = File(Guest.rootfs(this), "usr/share/X11/xkb")
            if (!xkb.isDirectory) throw java.io.IOException("Keyboard layouts are missing. Run \"Install demo programs\" first.")
            val dir = File(Guest.rootfs(this), RUNTIME_DIR.removePrefix("/")).apply { mkdirs() }
            dir.setReadable(false, false); dir.setReadable(true, true)
            // Full resolution, drawn by the GPU. Programs are told the screen is SCALE times smaller (as on a
            // high-density display), so they are sharp if they support that and enlarged if not.
            compositor = nativeStart(holder.surface, File(dir, "wayland-0").path, xkb.path, width, height, SCALE, intent.getBooleanExtra(FULLSCREEN, false))
            scaleX = 1f / SCALE
            scaleY = 1f / SCALE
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

    /** Captures the mouse (Android then sends movement instead of positions) or gives it back. */
    private fun setCaptured(on: Boolean) {
        if (on == captured) return
        releaseAll()   // button state differs between the two modes
        captured = on
        padX = Float.NaN
        if (compositor != 0L) nativeCapture(compositor, on)
        if (on) { screen.requestFocus(); screen.requestPointerCapture() } else screen.releasePointerCapture()
        say(if (on) "Mouse captured. Ctrl+Alt+G releases it." else "Mouse released.")
    }

    /** Movement, buttons and scrolling of a captured mouse or touchpad. */
    private fun capturedPointer(e: MotionEvent) {
        if (compositor == 0L) return
        if (e.actionMasked == MotionEvent.ACTION_SCROLL) {
            nativeAxis(compositor, e.getAxisValue(MotionEvent.AXIS_HSCROLL) * SCROLL_PIXELS, -e.getAxisValue(MotionEvent.AXIS_VSCROLL) * SCROLL_PIXELS)
            return
        }
        if (e.isFromSource(InputDevice.SOURCE_MOUSE_RELATIVE)) {
            if (e.actionMasked == MotionEvent.ACTION_MOVE) {
                // x and y are the movement itself. Samples Android batched into the history count too.
                var dx = e.x; var dy = e.y
                for (i in 0 until e.historySize) { dx += e.getHistoricalX(i); dy += e.getHistoricalY(i) }
                moved(dx * POINTER_SPEED, dy * POINTER_SPEED)
            }
        } else {   // a touchpad reports where the finger is on the pad
            val range = e.device?.getMotionRange(MotionEvent.AXIS_X, e.source)?.range ?: 0f
            val k = if (range > 0f) screen.width * PAD_SWIPE / range else 1f
            when (e.actionMasked) {
                MotionEvent.ACTION_DOWN -> { padX = e.x; padY = e.y }
                MotionEvent.ACTION_MOVE -> if (!padX.isNaN()) { moved((e.x - padX) * k, (e.y - padY) * k); padX = e.x; padY = e.y }
                MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> padX = Float.NaN
            }
        }
        syncButtons(e.buttonState)
        note("captured ${MotionEvent.actionToString(e.actionMasked)} buttons=${e.buttonState}")
    }

    private fun moved(dx: Float, dy: Float) {
        if (dx != 0f || dy != 0f) nativeRelative(compositor, dx * scaleX, dy * scaleY)
    }

    /** Sends [e] to the desktop. True if the key was used here; false if Android should handle it as usual. */
    private fun handleKey(e: KeyEvent): Boolean {
        // scanCode is the Linux key code for physical keyboards (0 for on-screen keyboards, handled later).
        note("key ${KeyEvent.keyCodeToString(e.keyCode)} scan=${e.scanCode} ${if (e.action == KeyEvent.ACTION_DOWN) "down" else "up"}" +
            if (e.scanCode == 0) " (no scan code: not forwarded)" else if (e.keyCode in SYSTEM_KEYS) " (kept by Android)" else "")
        if (e.keyCode == CAPTURE_KEY) {
            if (e.action == KeyEvent.ACTION_DOWN && e.isCtrlPressed && e.isAltPressed) {
                if (e.repeatCount == 0) setCaptured(!captured)
                captureKeyDown = true
                return true
            }
            if (captureKeyDown) {   // the rest of that key press stays here too
                if (e.action == KeyEvent.ACTION_UP) captureKeyDown = false
                return true
            }
        }
        if (compositor == 0L || e.scanCode == 0 || e.keyCode in SYSTEM_KEYS) return false
        if (e.repeatCount == 0) nativeKey(compositor, e.scanCode, e.action == KeyEvent.ACTION_DOWN)   // clients repeat keys themselves
        return true
    }

    override fun dispatchKeyEvent(e: KeyEvent): Boolean = if (handleKey(e)) true else super.dispatchKeyEvent(e)

    override fun onResume() {
        super.onResume()
        current = this
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        // Android drops pointer capture with the focus; take it again when the focus comes back.
        if (hasFocus && captured) screen.requestPointerCapture()
    }

    override fun onPointerCaptureChanged(hasCapture: Boolean) {
        super.onPointerCaptureChanged(hasCapture)
        // Taken away while we have the focus (by the system): go back to normal pointer mode so the two agree.
        if (!hasCapture && captured && hasWindowFocus()) setCaptured(false)
    }

    override fun onPause() {
        if (current === this) current = null
        setCaptured(false)
        releaseAll()
        super.onPause()
    }

    override fun surfaceDestroyed(holder: SurfaceHolder) {
        releaseAll()
        captured = false
        client?.destroy()
        client = null
        nativeStop(compositor)
        compositor = 0L
    }
}
