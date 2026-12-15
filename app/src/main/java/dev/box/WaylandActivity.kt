package dev.box

import android.app.Activity
import android.app.AlertDialog
import android.content.ClipData
import android.content.ClipboardManager
import android.content.ContentValues
import android.content.Intent
import android.graphics.Color
import android.os.Build
import android.os.Bundle
import android.os.SystemClock
import android.provider.MediaStore
import android.provider.Settings
import android.view.Gravity
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.PointerIcon
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.view.ViewGroup
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.WindowManager
import android.widget.Button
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
        /** Screen pinning stopped the window from floating or resizing. Keys are taken by BoxKeyService (an accessibility service) instead. */
        const val PIN_SCREEN = false
        /** The window that has the focus, for BoxKeyService. */
        @Volatile var active: WaylandActivity? = null
        /** Two Back presses this close together leave the desktop; a single Back is passed to it as Escape. */
        private const val DOUBLE_BACK_MS = 700L
        const val FULLSCREEN = "fullscreen"   // the one program is a desktop and should fill the screen
        private const val RUNTIME_DIR = "/tmp/box-wayland"   // as seen inside the system
        init { System.loadLibrary("boxwl") }

        @JvmStatic private external fun nativeStart(surface: Surface, socket: String, xkbRoot: String, width: Int, height: Int, scale: Int, fullscreen: Boolean): Long
        @JvmStatic private external fun nativeStop(handle: Long)
        @JvmStatic private external fun nativeRenderer(handle: Long): Boolean
        @JvmStatic private external fun nativeFps(handle: Long): Int
        @JvmStatic private external fun nativeMotion(handle: Long, x: Float, y: Float)
        @JvmStatic private external fun nativeButton(handle: Long, code: Int, pressed: Boolean)
        @JvmStatic private external fun nativeAxis(handle: Long, dx: Float, dy: Float)
        @JvmStatic private external fun nativeKey(handle: Long, code: Int, pressed: Boolean)
        @JvmStatic private external fun nativeRelative(handle: Long, dx: Float, dy: Float)
        @JvmStatic private external fun nativeTouch(handle: Long, kind: Int, slot: Int, x: Float, y: Float)
        @JvmStatic private external fun nativeTouchFrame(handle: Long)
        @JvmStatic private external fun nativeLocked(handle: Long): Boolean
        @JvmStatic private external fun nativeSetOutput(handle: Long, width: Int, height: Int, hz: Float)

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
    private val touchSlots = sortedSetOf<Int>()   // pointer ids of the fingers (and pen tips) on the screen
    private var client: Process? = null
    private var lastBack = 0L
    private lateinit var messages: TextView
    private lateinit var diagButton: Button
    private var diagRunning = false
    private var diagMarks = 0
    private lateinit var inputInfo: TextView
    /** The frames-per-second counter, switched in System Diagnostics > Graphics. */
    private lateinit var fpsView: TextView
    private val lines = ArrayDeque<String>()

    /** Updates the frame-rate counter twice a second while the desktop runs. */
    private val fpsTick = object : Runnable {
        override fun run() {
            if (compositor != 0L && fpsView.visibility == View.VISIBLE) fpsView.text = "fps: ${nativeFps(compositor)}"
            window.decorView.postDelayed(this, 500)
        }
    }

    override fun onCreate(b: Bundle?) {
        super.onCreate(b)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        if (Build.VERSION.SDK_INT >= 28) window.attributes = window.attributes.apply {
            layoutInDisplayCutoutMode = if (Build.VERSION.SDK_INT >= 30) WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS
                else WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES
        }
        hideSystemBars()
        // Stay in the foreground oom-adj class: MIUI's freezer suspends and kills the process
        // otherwise, which looks exactly like a hung desktop.
        DesktopService.start(this)
        val screen = SurfaceView(this).apply { holder.addCallback(this@WaylandActivity) }
        screenView = screen
        messages = TextView(this).apply { setTextColor(Color.WHITE); textSize = 12f; setPadding(dp(12), dp(8), dp(12), dp(8)) }
        inputInfo = TextView(this).apply {
            setTextColor(Color.parseColor("#9FE8A8")); textSize = 12f; typeface = android.graphics.Typeface.MONOSPACE
            setPadding(dp(12), dp(8), dp(12), dp(8)); text = "Input: move the mouse or press a key"
        }
        fpsView = TextView(this).apply {
            setTextColor(Color.WHITE); textSize = 13f; typeface = android.graphics.Typeface.MONOSPACE
            setBackgroundColor(Color.parseColor("#AA000000"))
            setPadding(dp(10), dp(4), dp(10), dp(4)); text = "fps: –"
        }
        setContentView(FrameLayout(this).apply {
            // Captured mouse events go to whichever view has focus: keep the focus on this root, never on a child.
            deskRoot = this
            descendantFocusability = ViewGroup.FOCUS_BLOCK_DESCENDANTS
            isFocusable = true; isFocusableInTouchMode = true
            addView(screen)
            addView(inputInfo, FrameLayout.LayoutParams(-1, -2, Gravity.TOP))
            addView(messages, FrameLayout.LayoutParams(-1, -2, Gravity.BOTTOM))
            // Below the input-info bar (shown by Ctrl+Alt+D), at the top-left corner.
            addView(fpsView, FrameLayout.LayoutParams(-2, -2, Gravity.TOP or Gravity.START).apply { setMargins(dp(8), dp(44), 0, 0) })
            diagButton = Button(this@WaylandActivity).apply {
                text = "Run diagnostics"; setAllCaps(false); alpha = 0.85f
                setOnClickListener { diagClick() }
            }
            addView(diagButton, FrameLayout.LayoutParams(-2, -2, Gravity.TOP or Gravity.END).apply { setMargins(0, dp(40), dp(16), 0) })
            splash = startSplash(this)
        })
        // The debug overlay is Android UI on top of the desktop: it would hide part of the screen and take the mouse there.
        // It stays out of the way until Ctrl+Alt+D (or three fingers are not needed: a key is enough).
        setOverlay(false)
        // The frame-rate counter is a setting of its own (System Diagnostics > Graphics), shown wherever it was left.
        fpsView.visibility = if (getSharedPreferences("box", MODE_PRIVATE).getBoolean("fps_overlay", false)) View.VISIBLE else View.GONE
        say("Back is sent to the desktop as Esc; press Back twice quickly to close. Ctrl+Alt+D hides this overlay.")
    }

    private var overlayOn = false
    private fun setOverlay(on: Boolean) {
        overlayOn = on
        val v = if (on) View.VISIBLE else View.GONE
        inputInfo.visibility = v; messages.visibility = v; diagButton.visibility = v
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
        clipLog("window focus $hasFocus")
        if (hasFocus) { active = this; hideSystemBars(); androidClipChanged("focus") } else if (active === this) active = null
    }

    override fun onResume() {
        super.onResume()
        hideSystemBars()
        if (PIN_SCREEN) runCatching { startLockTask() } else runCatching { stopLockTask() }   // an older version pinned the screen
        // The counter may have been switched in System Diagnostics while the desktop was away.
        fpsView.visibility = if (getSharedPreferences("box", MODE_PRIVATE).getBoolean("fps_overlay", false)) View.VISIBLE else View.GONE
        window.decorView.removeCallbacks(fpsTick)
        window.decorView.postDelayed(fpsTick, 500)
    }

    // ---- diagnostics: runs /usr/local/bin/box-diag in the guest next to the running desktop (see assets/box/diag.sh) ----

    private fun diagClick() {
        if (!diagRunning) startDiagnostics() else {
            // During the stall test every tap is a timestamp, compared afterwards with the stalls the script measures.
            diagMarks++
            runCatching {
                File(Guest.rootfs(this), "tmp/box-diag-marks").appendText(java.lang.String.format(java.util.Locale.US, "%.3f\n", SystemClock.elapsedRealtime() / 1000.0))
            }
            diagButton.text = "Tap when it stalls ($diagMarks)"
        }
    }

    private fun startDiagnostics() {
        diagRunning = true
        diagMarks = 0
        runCatching { File(Guest.rootfs(this), "tmp/box-diag-marks").delete() }
        diagButton.text = "Diagnostics running..."
        say("Diagnostics started: about 1 minute. Leave the desktop idle; when the button says \"Tap when it stalls\", tap it each time you feel a stall.")
        Thread {
            var ok = false
            runCatching {
                val p = Guest.process(this, "sh /usr/local/bin/box-diag").start()
                p.inputStream.bufferedReader().forEachLine { line ->
                    if (line.startsWith("##PROGRESS")) {
                        val msg = line.removePrefix("##PROGRESS ").trim()
                        say("Diagnostics $msg")
                        runOnUiThread { if (msg.contains("Stall test")) diagButton.text = "Tap when it stalls ($diagMarks)" else if (diagMarks == 0) diagButton.text = "Diagnostics running..." }
                    }
                    if (line.startsWith("##DONE")) ok = true
                }
                p.waitFor()
            }
            val where = if (ok) saveReport() else null
            runOnUiThread {
                diagRunning = false
                diagButton.text = "Run diagnostics"
                say(if (where != null) "Diagnostics done. Report saved to $where" else "Diagnostics failed; no report was written.")
            }
        }.start()
    }

    /** Copies the guest's report to Downloads/Box (visible in the Files app); returns where it went, or null. */
    private fun saveReport(): String? = runCatching {
        val src = File(Guest.rootfs(this), "root/box-diag.txt")
        if (!src.isFile) return@runCatching null
        val name = "box-diag-" + java.text.SimpleDateFormat("yyyyMMdd-HHmmss", java.util.Locale.US).format(java.util.Date()) + ".txt"
        if (Build.VERSION.SDK_INT >= 29) {
            val values = ContentValues().apply {
                put(MediaStore.Downloads.DISPLAY_NAME, name)
                put(MediaStore.Downloads.MIME_TYPE, "text/plain")
                put(MediaStore.Downloads.RELATIVE_PATH, "Download/Box")
            }
            val uri = contentResolver.insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, values) ?: return@runCatching null
            contentResolver.openOutputStream(uri)?.use { it.write(src.readBytes()) }
            "Downloads/Box/$name"
        } else {
            val dir = getExternalFilesDir(null) ?: return@runCatching null
            File(dir, name).also { src.copyTo(it, true) }.path
        }
    }.getOrNull()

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
        surfaceHolder = holder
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
            runtimeDir = dir
            outW = width; outH = height; outHz = (display?.refreshRate ?: 60f)
            // Android keeps an app at a lower rate unless it asks: ask for the panel's fastest mode at its own size.
            runCatching {
                val cur = display?.mode
                val best = display?.supportedModes?.filter { cur != null && it.physicalWidth == cur.physicalWidth && it.physicalHeight == cur.physicalHeight }
                    ?.maxByOrNull { it.refreshRate }
                if (best != null) {
                    outHz = best.refreshRate
                    window.attributes = window.attributes.apply { preferredDisplayModeId = best.modeId }
                }
            }
            publishModes()
            // Start at the panel's own refresh rate (the compositor begins at 60 Hz).
            nativeSetOutput(started, width, height, outHz)
            hintFrameRate(outHz)
            window.decorView.isFocusable = true
            // The desktop draws its own pointer; Android's arrow on top of it would be a second one.
            window.decorView.pointerIcon = PointerIcon.getSystemIcon(this, PointerIcon.TYPE_NULL)
            window.decorView.setOnCapturedPointerListener { _, e -> capturedEvent(e) }
            deskRoot.setOnCapturedPointerListener { _, e -> capturedEvent(e) }
            followPointerLock()
            startClipboard()
            window.decorView.addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ -> fitToWindow() }
            askForKeyService()
            AudioBridge.start(Guest.rootfs(this))
            MediaBridge.start(Guest.rootfs(this))
            window.decorView.postDelayed({
                if (compositor == started && started != 0L)
                    say("Screen ${width}x$height, drawn by " + if (nativeRenderer(started)) "the GPU (OpenGL ES)" else "the CPU (OpenGL ES unavailable)")
            }, 700)
            heldButtons = 0
            touchSlots.clear()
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

    private var captured = false
    private var surfaceHolder: SurfaceHolder? = null
    private var runtimeDir: File? = null
    private var outW = 0
    private var outH = 0
    private var outHz = 60f
    private lateinit var deskRoot: FrameLayout
    private var capturedEvents = 0

    /**
     * The mouse always belongs to the desktop: Android's pointer capture hands over raw movement only, so the Android
     * pointer never reaches a screen edge (no edge gestures) and Box moves KWin's cursor itself. Capture is dropped when
     * the window loses focus, so it is asked for again whenever it is missing.
     */
    private fun followPointerLock() {
        val view = window.decorView
        if (compositor != 0L) checkDisplayRequest()
        if (compositor != 0L && ++clipTick % 5 == 0) { checkClipboardOut(); fitToWindow() }
        if (compositor != 0L && hasWindowFocus()) {
            if (!deskRoot.isFocused) deskRoot.requestFocus()
            if (!deskRoot.hasPointerCapture()) deskRoot.requestPointerCapture()
            val locked = nativeLocked(compositor)
            if (locked != captured) {
                captured = locked
                note(if (locked) "pointer locked by the program" else "pointer lock released")
            }
        }
        view.postDelayed({ followPointerLock() }, 100)
    }

    // ---- display settings: the guest tool box-display (assets/box/display.sh) asks for a resolution and refresh rate ----

    private fun nativeSize(): Pair<Int, Int> {
        val m = display?.mode
        return if (m != null) maxOf(m.physicalWidth, m.physicalHeight) to minOf(m.physicalWidth, m.physicalHeight) else outW to outH
    }

    /** Writes what the screen can do where the guest can read it: resolutions (the panel's, and fractions of it) and refresh rates. */
    private fun publishModes() {
        val dir = runtimeDir ?: return
        runCatching {
            val (nw, nh) = nativeSize()
            val landscape = outW >= outH
            val res = listOf(1.0, 0.9, 0.8, 0.75, 2.0 / 3, 0.6, 0.5).map { f ->
                var w = (nw * f / 8).toInt() * 8; var h = (nh * f / 2).toInt() * 2
                if (!landscape) { val t = w; w = h; h = t }
                "${w}x$h"
            }.distinct()
            val hz = (display?.supportedModes ?: emptyArray()).filter { it.physicalWidth * it.physicalHeight == nw * nh }
                .map { Math.round(it.refreshRate) }.distinct().sorted().ifEmpty { listOf(Math.round(outHz)) }
            File(dir, "box-modes").writeText("current ${outW}x$outH@${Math.round(outHz)}\n" + res.joinToString("") { "res $it\n" } + hz.joinToString("") { "hz $it\n" })
        }
    }

    /** Tells Android the rate this surface is meant to run at (API 30+), on top of the preferred display mode. */
    private fun hintFrameRate(hz: Float) {
        if (android.os.Build.VERSION.SDK_INT >= 30) runCatching { surfaceHolder?.surface?.setFrameRate(hz, android.view.Surface.FRAME_RATE_COMPATIBILITY_DEFAULT) }
    }

    private fun checkDisplayRequest() {
        val dir = runtimeDir ?: return
        val f = File(dir, "box-request")
        if (!f.exists()) return
        val text = runCatching { f.readText().trim() }.getOrDefault("")
        runCatching { f.delete() }
        val m = Regex("(\\d+)x(\\d+)@(\\d+)").matchEntire(text) ?: return
        val (w, h, hz) = m.destructured.toList().map { it.toInt() }
        if (w < 320 || h < 240 || w > 8192 || h > 8192) return
        runOnUiThread {
            // The refresh rate is the panel's: pick its display mode (same size as now, closest rate).
            runCatching {
                val cur = display?.mode
                val best = display?.supportedModes?.filter { cur != null && it.physicalWidth == cur.physicalWidth && it.physicalHeight == cur.physicalHeight }
                    ?.minByOrNull { Math.abs(it.refreshRate - hz) }
                if (best != null) window.attributes = window.attributes.apply { preferredDisplayModeId = best.modeId }
            }
            // The resolution is what Box draws: a fixed-size surface that Android scales to the panel.
            surfaceHolder?.setFixedSize(w, h)
            userRes = w to h
            outW = w; outH = h; outHz = hz.toFloat()
            val viewW = window.decorView.width.takeIf { it > 0 } ?: w
            val viewH = window.decorView.height.takeIf { it > 0 } ?: h
            scaleX = (w.toFloat() / SCALE) / viewW
            scaleY = (h.toFloat() / SCALE) / viewH
            nativeSetOutput(compositor, w, h, hz.toFloat())
            hintFrameRate(hz.toFloat())
            publishModes()
            say("Display: ${w}x$h at $hz Hz")
        }
    }

    // ---- floating window: the desktop follows the size of the window ----

    private var userRes: Pair<Int, Int>? = null   // a resolution chosen with box-display stays, whatever the window size

    private lateinit var screenView: SurfaceView
    private var fitW = 0
    private var fitH = 0

    /**
     * A floating window can be larger than the display or sit partly off it (freeform places it a little in from the corner): the part
     * outside is never seen. The desktop is sized to the part that is on the display, and the surface view is shrunk to match.
     */
    private fun fitToWindow() {
        if (compositor == 0L) return
        val v = window.decorView
        if (v.width <= 0 || v.height <= 0) return
        val loc = IntArray(2); v.getLocationOnScreen(loc)
        val dm = android.util.DisplayMetrics()
        @Suppress("DEPRECATION") windowManager.defaultDisplay.getRealMetrics(dm)
        // In a freeform window getLocationOnScreen can report 0,0 for a window that sits a little in from the corner, so the window
        // bounds Android reports for it (display coordinates, Android 11+) are used as well; the larger offset wins.
        var ox = maxOf(loc[0], 0); var oy = maxOf(loc[1], 0)
        if (android.os.Build.VERSION.SDK_INT >= 30) {
            val b = windowManager.currentWindowMetrics.bounds
            ox = maxOf(ox, b.left); oy = maxOf(oy, b.top)
        }
        val vw = minOf(v.width, maxOf(dm.widthPixels - ox, 160))
        val vh = minOf(v.height, maxOf(dm.heightPixels - oy, 120))
        if (vw == fitW && vh == fitH) return
        fitW = vw; fitH = vh
        note("window at $ox,$oy size ${v.width}x${v.height} -> desktop view ${vw}x$vh")
        screenView.layoutParams = FrameLayout.LayoutParams(vw, vh)
        onViewResized(vw, vh)
    }

    private fun onViewResized(vw: Int, vh: Int) {
        if (compositor == 0L || vw <= 0 || vh <= 0) return
        val (w, h) = userRes ?: ((vw / RENDER_DIVISOR) to (vh / RENDER_DIVISOR))
        if (w < 160 || h < 120) return
        if (w != outW || h != outH) {
            surfaceHolder?.setFixedSize(w, h)
            outW = w; outH = h
            nativeSetOutput(compositor, w, h, outHz)
            publishModes()
        }
        scaleX = (w.toFloat() / SCALE) / vw
        scaleY = (h.toFloat() / SCALE) / vh
        note("window ${vw}x$vh -> desktop ${w}x$h")
    }

    // ---- keys: BoxKeyService (an accessibility service) hands them over before Android's own shortcuts see them ----

    private fun keyServiceOn(): Boolean =
        (Settings.Secure.getString(contentResolver, Settings.Secure.ENABLED_ACCESSIBILITY_SERVICES) ?: "").contains("BoxKeyService")

    private fun askForKeyService() {
        if (keyServiceOn()) return
        val prefs = getSharedPreferences("box", MODE_PRIVATE)
        if (prefs.getBoolean("keys_declined", false)) return
        runCatching {
            AlertDialog.Builder(this)
                .setTitle("Keyboard shortcuts")
                .setMessage("Android keeps keys like Win and Alt+Tab for itself. Turn on \"Box keyboard\" in Accessibility settings (under installed apps) and they go to the desktop while Box is in front.")
                .setPositiveButton("Open settings") { _, _ -> startActivity(Intent(Settings.ACTION_ACCESSIBILITY_SETTINGS)) }
                .setNegativeButton("Not now", null)
                .setNeutralButton("Don't ask again") { _, _ -> prefs.edit().putBoolean("keys_declined", true).apply() }
                .show()
        }
    }

    /** A physical key for the desktop. False when Android should keep it (Back, Home, volume, on-screen keyboard keys, ...). */
    fun forwardKey(e: KeyEvent): Boolean {
        if (compositor == 0L || e.scanCode == 0 || e.keyCode in SYSTEM_KEYS) return false
        if (e.keyCode == KeyEvent.KEYCODE_D && e.isCtrlPressed && e.isAltPressed) {
            if (e.action == KeyEvent.ACTION_UP) setOverlay(!overlayOn)
            return true
        }
        if (e.repeatCount == 0) nativeKey(compositor, e.scanCode, e.action == KeyEvent.ACTION_DOWN)   // clients repeat keys themselves
        return true
    }

    // ---- clipboard: the guest tool box-clipboard (assets/box/clipboard.sh) exchanges text with KDE's clipboard (Klipper) through two files ----

    private var clip: ClipboardManager? = null
    private var lastClip: String? = null
    private var clipOutStamp = 0L
    private var clipTick = 0

    private fun startClipboard() {
        val cm = getSystemService(ClipboardManager::class.java) ?: return
        clip = cm
        cm.addPrimaryClipChangedListener { androidClipChanged("android clipboard changed") }
    }

    /** A line in /tmp/box-wayland/box-clip-android.log (the diagnostics report shows it): what this code did and why. */
    private fun clipLog(msg: String) {
        runCatching {
            val f = File(runtimeDir ?: return, "box-clip-android.log")
            if (f.length() > 60_000) f.delete()
            f.appendText(java.text.SimpleDateFormat("HH:mm:ss.SSS", java.util.Locale.US).format(java.util.Date()) + " " + msg + "\n")
        }
    }

    /** Android's clipboard changed (or the window got the focus, which is when Android lets an app read it): pass the text on. */
    private fun androidClipChanged(why: String) {
        val dir = runtimeDir ?: return
        if (compositor == 0L) { clipLog("$why: no compositor yet"); return }
        val clipData = runCatching { clip?.primaryClip }.getOrNull()
        val text = runCatching { clipData?.takeIf { it.itemCount > 0 }?.getItemAt(0)?.coerceToText(this)?.toString() }.getOrNull()
        if (text == null) { clipLog("$why: could not read Android's clipboard (hasFocus=${hasWindowFocus()}, clip ${if (clipData == null) "null" else "with ${clipData.itemCount} items"})"); return }
        if (text.isEmpty()) { clipLog("$why: clipboard is empty"); return }
        if (text == lastClip) { clipLog("$why: same text as last time (${text.length} chars), nothing to send"); return }
        if (text.length > 1_000_000) { clipLog("$why: too long (${text.length} chars)"); return }
        lastClip = text
        clipLog("$why: sending ${text.length} chars to the desktop")
        Thread {
            runCatching {
                val tmp = File(dir, "box-clip-in.tmp"); tmp.writeText(text); tmp.renameTo(File(dir, "box-clip-in"))
            }
        }.start()
    }

    /** The desktop copied something: put it on Android's clipboard. */
    private fun checkClipboardOut() {
        val f = File(runtimeDir ?: return, "box-clip-out")
        if (!f.exists()) return
        val stamp = f.lastModified()
        if (stamp == clipOutStamp) return
        clipOutStamp = stamp
        val text = runCatching { f.readText() }.getOrNull() ?: return
        if (text.isEmpty() || text == lastClip) return
        lastClip = text
        clipLog("desktop text (${text.length} chars) put on Android's clipboard")
        runCatching { clip?.setPrimaryClip(ClipData.newPlainText("Box", text)) }
    }

    private fun capturedEvent(e: MotionEvent): Boolean {
        if (compositor == 0L) return false
        when (e.actionMasked) {
            MotionEvent.ACTION_SCROLL -> nativeAxis(compositor,
                e.getAxisValue(MotionEvent.AXIS_HSCROLL) * SCROLL_PIXELS,
                -e.getAxisValue(MotionEvent.AXIS_VSCROLL) * SCROLL_PIXELS)
            else -> {
                // Captured movement is relative: the dedicated axes when the device reports them, else x and y.
                var dx = e.getAxisValue(MotionEvent.AXIS_RELATIVE_X)
                var dy = e.getAxisValue(MotionEvent.AXIS_RELATIVE_Y)
                if (dx == 0f && dy == 0f && e.isFromSource(InputDevice.SOURCE_MOUSE_RELATIVE)) { dx = e.x; dy = e.y }
                // Panel pixels to drawn pixels: the same hand movement crosses the screen at any resolution.
                if (dx != 0f || dy != 0f) nativeRelative(compositor, dx * scaleX * SCALE, dy * scaleY * SCALE)
                syncButtons(e.buttonState)
                capturedEvents++
                if (capturedEvents % 20 == 1) note("captured mouse: $capturedEvents events, last move $dx,$dy")
            }
        }
        return true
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
        for (slot in touchSlots.toList()) nativeTouch(compositor, 2, slot, 0f, 0f)
        touchSlots.clear()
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
        } else touchTo(e)   // finger or pen: real touch points, not a left-click that follows one
        return true
    }

    /**
     * Fingers and pen tips are sent as wl_touch points, so the desktop sees a real touchscreen: taps, drags of
     * windows and (through KWin) multi-finger gestures in apps. Every point keeps its slot — Android's pointer id —
     * until it lifts, so a pinch arrives as two points and not as two clicks.
     */
    private fun touchTo(e: MotionEvent) {
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                val slot = e.getPointerId(0)
                touchSlots.add(slot)
                nativeTouch(compositor, 0, slot, e.getX(0) * scaleX, e.getY(0) * scaleY)
            }
            MotionEvent.ACTION_POINTER_DOWN -> {
                val i = e.actionIndex
                val slot = e.getPointerId(i)
                touchSlots.add(slot)
                nativeTouch(compositor, 0, slot, e.getX(i) * scaleX, e.getY(i) * scaleY)
            }
            MotionEvent.ACTION_MOVE ->
                for (i in 0 until e.pointerCount) {
                    val slot = e.getPointerId(i)
                    nativeTouch(compositor, 1, slot, e.getX(i) * scaleX, e.getY(i) * scaleY)
                }
            MotionEvent.ACTION_POINTER_UP -> {
                val slot = e.getPointerId(e.actionIndex)
                touchSlots.remove(slot)
                nativeTouch(compositor, 2, slot, 0f, 0f)
            }
            MotionEvent.ACTION_UP -> {
                for (slot in touchSlots.toList()) nativeTouch(compositor, 2, slot, 0f, 0f)
                touchSlots.clear()
            }
            MotionEvent.ACTION_CANCEL -> {
                nativeTouch(compositor, 3, 0, 0f, 0f)
                touchSlots.clear()
            }
        }
        // One wl_touch frame closes this sample: every point that moved in it has been sent, and the
        // client sees them together instead of one point at a time.
        nativeTouchFrame(compositor)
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
        // Ctrl+Alt+D shows or hides the debug overlay (never sent to the desktop).
        if (e.keyCode == KeyEvent.KEYCODE_D && e.isCtrlPressed && e.isAltPressed) {
            if (e.action == KeyEvent.ACTION_UP) setOverlay(!overlayOn)
            return true
        }
        // scanCode is the Linux key code for physical keyboards (0 for on-screen keyboards, handled later).
        // (With BoxKeyService on, physical keys never get here: the service sends them through forwardKey.)
        note("key ${KeyEvent.keyCodeToString(e.keyCode)} scan=${e.scanCode} ${if (e.action == KeyEvent.ACTION_DOWN) "down" else "up"}" +
            if (e.scanCode == 0) " (no scan code: not forwarded)" else if (e.keyCode in SYSTEM_KEYS) " (kept by Android)" else "")
        if (!forwardKey(e)) return super.dispatchKeyEvent(e)
        return true
    }

    override fun onPause() {
        releaseAll()
        super.onPause()
    }

    /** The start-up splash over the desktop that is starting (see Splash.kt): only for KDE, and only if the guest has Plymouth. */
    private var splash: SplashView? = null
    private val handler = android.os.Handler(android.os.Looper.getMainLooper())

    private fun startSplash(root: FrameLayout): SplashView? {
        val wanted = intent.getBooleanExtra(FULLSCREEN, false) && (intent.getStringExtra(COMMAND) ?: "").contains("start-kde") && Splash.available(this)
        val g = Splash.geometry(this)
        val dir = if (wanted) Splash.prepare(this, g) else null
        if (dir == null) { Splash.dir(this).deleteRecursively(); return null }     // no BOX_FB for this session
        val v = SplashView(this, g, dir)
        v.onGone = { (v.parent as? ViewGroup)?.removeView(v); splash = null }
        root.addView(v, FrameLayout.LayoutParams(-1, -1))
        val started = android.os.SystemClock.elapsedRealtime()
        // The desktop says it is up by making a file; if it never does (the session failed), the picture does not stay over the error.
        handler.post(object : Runnable {
            override fun run() {
                val sv = splash ?: return
                if (sv.readyToLeave(this@WaylandActivity) || android.os.SystemClock.elapsedRealtime() - started > 120_000) sv.fadeOut()
                else handler.postDelayed(this, 200)
            }
        })
        return v
    }

    override fun onDestroy() {
        handler.removeCallbacksAndMessages(null)
        DesktopService.stop(this)
        if (active === this) active = null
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
