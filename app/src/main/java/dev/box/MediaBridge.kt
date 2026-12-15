package dev.box

import android.util.Log
import java.io.File

/**
 * Video decode for the guest. Firefox's VA-API driver inside the system folder (box_drv_video.so) forwards H.264/VP8/VP9
 * pictures over tmp/box-media.sock; the native side decodes them with MediaCodec and returns each frame as a linear
 * dma-heap buffer, which the guest imports as a dmabuf. Nothing is converted by the CPU beyond the copy out of the
 * decoder, and no gralloc tiling can leak into the guest.
 */
object MediaBridge {
    /** Whether libboxmedia.so loaded. An APK built before the native library was packaged made the class
     * initializer throw an UnsatisfiedLinkError inside surfaceChanged, which killed WaylandActivity and with
     * it the whole session (and its clipboard bridge). Hardware video decode now just stays off instead:
     * the guest's VA-API driver finds no socket, Firefox falls back to software decoding. */
    val available: Boolean = runCatching { System.loadLibrary("boxmedia") }.isSuccess
        .also { if (!it) Log.e("boxmedia", "libboxmedia.so could not be loaded; hardware video decode is off") }

    private var started = false

    @JvmStatic
    private external fun nativeStart(sockPath: String): Int

    @Synchronized
    fun start(root: File) {
        if (started || !available) return
        started = true
        runCatching {
            val sock = File(root, "tmp/box-media.sock")
            sock.parentFile?.mkdirs()
            sock.delete()   // a stale socket would make bind() fail
            nativeStart(sock.absolutePath)
        }
    }
}
