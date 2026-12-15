package dev.box

import java.io.File

/**
 * Video decode for the guest. Firefox's VA-API driver inside the system folder (box_drv_video.so) forwards H.264/VP8/VP9
 * pictures over tmp/box-media.sock; the native side decodes them with MediaCodec and returns each frame as a linear
 * dma-heap buffer, which the guest imports as a dmabuf. Nothing is converted by the CPU beyond the copy out of the
 * decoder, and no gralloc tiling can leak into the guest.
 */
object MediaBridge {
    private var started = false

    @JvmStatic
    private external fun nativeStart(sockPath: String): Int

    @Synchronized
    fun start(root: File) {
        if (started) return
        started = true
        runCatching {
            val sock = File(root, "tmp/box-media.sock")
            sock.parentFile?.mkdirs()
            sock.delete()   // a stale socket would make bind() fail
            nativeStart(sock.absolutePath)
        }
    }

    init {
        System.loadLibrary("boxmedia")
    }
}
