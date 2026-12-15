package dev.box

import android.content.Context
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.RectF
import android.os.SystemClock
import android.util.DisplayMetrics
import android.view.View
import android.view.WindowManager
import androidx.compose.ui.graphics.asAndroidBitmap
import java.io.File
import java.io.RandomAccessFile
import java.nio.MappedByteBuffer
import java.nio.channels.FileChannel
import kotlin.math.roundToInt

/**
 * Where the boot logo sits, and the pictures the guest's Plymouth draws. One screen, three steps:
 *  1. the start-up screen (BootSequence) shows the logo and a bar;
 *  2. the desktop starts behind a [SplashView] that shows what Plymouth, the distro's own boot splash, draws into boxld's stand-in /dev/fb0;
 *  3. when the desktop is up the splash fades out and the desktop is there.
 * The three agree on where the logo is: [Geometry].
 */
object Splash {
    /** The guest's framebuffer has this many times fewer pixels each way than the screen (the picture is enlarged to fit). */
    const val DIVISOR = 2
    private const val LOGO_DP_PAD = 80
    private const val LOGO_DP_PHONE = 64
    /** The logo sits this far above the middle, to leave room for the spinner under it. */
    private const val SHIFT_DP = 20
    const val DISSOLVE_MS = 460L
    /** The desktop starts the splash and tells the app it is up by making this file (in the guest's /tmp/box-wayland). */
    private const val DONE = "tmp/box-wayland/splash-done"

    class Geometry(val screenW: Int, val screenH: Int, val density: Float, val smallestDp: Float) {
        val fbW = screenW / DIVISOR / 2 * 2
        val fbH = screenH / DIVISOR / 2 * 2
        private val logoDp = if (smallestDp >= 600f) LOGO_DP_PAD else LOGO_DP_PHONE
        /** The logo's side in framebuffer pixels, and where its top left corner is there. */
        val logoFb = (logoDp * density / DIVISOR).roundToInt()
        val logoX = (fbW - logoFb) / 2
        val logoY = ((fbH - logoFb) / 2.0 - SHIFT_DP * density / DIVISOR).roundToInt()
        val scaleX = screenW.toFloat() / fbW
        val scaleY = screenH.toFloat() / fbH
        /** The logo's rectangle on the screen. */
        fun logoRect() = RectF(logoX * scaleX, logoY * scaleY, (logoX + logoFb) * scaleX, (logoY + logoFb) * scaleY)
    }

    @Suppress("DEPRECATION")
    fun geometry(c: Context): Geometry {
        val dm = DisplayMetrics()
        (c.getSystemService(Context.WINDOW_SERVICE) as WindowManager).defaultDisplay.getRealMetrics(dm)
        return Geometry(dm.widthPixels, dm.heightPixels, dm.density, minOf(dm.widthPixels, dm.heightPixels) / dm.density)
    }

    fun dir(c: Context) = File(c.filesDir, "splash")

    /** Is there a Plymouth to show? (Not if the guest has none, or ~/.box-no-splash is there.) */
    fun available(c: Context): Boolean {
        val root = Guest.rootfs(c)
        return Guest.useBoxld(c) && !File(root, "root/.box-no-splash").exists() &&
            listOf("usr/sbin/plymouthd", "sbin/plymouthd", "usr/bin/plymouthd").any { File(root, it).exists() }
    }

    /**
     * Makes the files boxld serves (the same layout as tools/boxroot/fbtree.sh): the pixels, their size, and the firmware logo, a BMP with
     * where it goes. Fresh each time, so no stale picture is on the screen at the start. Null if it cannot be done.
     */
    fun prepare(c: Context, g: Geometry): File? = runCatching {
        val d = dir(c)
        d.deleteRecursively()
        File(d, "bgrt").mkdirs()
        RandomAccessFile(File(d, "fb0"), "rw").use { it.setLength(g.fbW.toLong() * g.fbH * 4) }
        File(d, "fb0.geom").writeText("${g.fbW} ${g.fbH}\n")
        File(d, "bgrt/image").writeBytes(XiaomiLogo.bmp(g.logoFb))
        File(d, "bgrt/status").writeText("1\n"); File(d, "bgrt/type").writeText("0\n"); File(d, "bgrt/version").writeText("1\n")
        File(d, "bgrt/xoffset").writeText("${g.logoX}\n"); File(d, "bgrt/yoffset").writeText("${g.logoY}\n")
        d
    }.getOrNull()

    fun done(c: Context) = File(Guest.rootfs(c), DONE).exists()
}

/**
 * Shows the guest's framebuffer over the desktop that is starting. Until Plymouth has drawn its first picture the logo is drawn here, in
 * the same place, with a small spinner, so nothing changes between the start-up screen and the splash. [fadeOut] dissolves it.
 */
class SplashView(c: Context, private val g: Splash.Geometry, dir: File) : View(c) {
    private val file = RandomAccessFile(File(dir, "fb0"), "r")
    private val map: MappedByteBuffer = file.channel.map(FileChannel.MapMode.READ_ONLY, 0, g.fbW.toLong() * g.fbH * 4)
    private val frame = Bitmap.createBitmap(g.fbW, g.fbH, Bitmap.Config.ARGB_8888).apply { setHasAlpha(false) }   // the alpha byte is whatever Plymouth wrote
    private val logo = XiaomiLogo.render(g.logoFb).asAndroidBitmap()
    private val paint = Paint(Paint.FILTER_BITMAP_FLAG)
    private val arc = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE; color = Color.WHITE; strokeCap = Paint.Cap.ROUND }
    private val rect = RectF(0f, 0f, g.screenW.toFloat(), g.screenH.toFloat())
    private val start = SystemClock.elapsedRealtime()
    private var drawing = false          // Plymouth has drawn the logo itself
    private var fading = false
    /** Set once the dissolve has finished and the picture is no longer needed. */
    var onGone: (() -> Unit)? = null

    init { setBackgroundColor(Color.BLACK) }

    /** The middle of the logo in the framebuffer: white once Plymouth's bgrt theme has drawn the logo there. */
    private fun plymouthHasDrawn(): Boolean {
        val x = g.logoX + g.logoFb / 2; val y = g.logoY + g.logoFb / 2
        return map.getInt((y * g.fbW + x) * 4) != 0
    }

    override fun onDraw(canvas: Canvas) {
        if (!drawing && plymouthHasDrawn()) drawing = true
        if (drawing) {
            map.position(0)
            frame.copyPixelsFromBuffer(map)
            canvas.drawBitmap(frame, null, rect, paint)
        } else {
            canvas.drawColor(Color.BLACK)
            val r = g.logoRect()
            canvas.drawBitmap(logo, null, r, paint)
            // The spinner Plymouth will take over: a small arc under the logo.
            val size = 22f * resources.displayMetrics.density
            val cx = r.centerX(); val cy = r.bottom + size * 1.6f
            arc.strokeWidth = size / 8f
            val t = (SystemClock.elapsedRealtime() - start) % 1100 / 1100f * 360f
            canvas.drawArc(cx - size / 2, cy - size / 2, cx + size / 2, cy + size / 2, t, 270f, false, arc)
        }
        postInvalidateDelayed(33)   // Plymouth draws about 30 pictures a second at most
    }

    /** True once the desktop has said it is up and the picture has been on the screen for a moment. */
    fun readyToLeave(c: Context) = SystemClock.elapsedRealtime() - start > 1200 && Splash.done(c)

    fun fadeOut() {
        if (fading) return
        fading = true
        animate().alpha(0f).setDuration(Splash.DISSOLVE_MS).withEndAction { release(); onGone?.invoke() }.start()
    }

    private fun release() { runCatching { file.close() } }
    override fun onDetachedFromWindow() { release(); super.onDetachedFromWindow() }
}
