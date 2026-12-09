package dev.box

import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioTrack
import android.system.Os
import java.io.File
import java.io.FileInputStream

/**
 * Sound for the guest. Programs in the guest play through ALSA's default device, which /etc/asound.conf points at a named pipe
 * (tmp/box-audio.pcm in the system folder, raw 48 kHz 16-bit stereo). This reads that pipe and plays it with an AudioTrack.
 * The pipe is kept tiny so the reader sets the pace: a write blocks until the AudioTrack has played what came before it.
 */
object AudioBridge {
    private var thread: Thread? = null

    @Synchronized
    fun start(root: File) {
        if (thread?.isAlive == true) return
        val fifo = File(root, "tmp/box-audio.pcm")
        runCatching {
            fifo.parentFile?.mkdirs()
            if (!fifo.exists()) Os.mkfifo(fifo.path, 0x1b6)   // 0666
        }.onFailure { return }
        thread = Thread({ pump(fifo) }, "box-audio").also { it.isDaemon = true; it.start() }
    }

    private fun pump(fifo: File) {
        val rate = 48000
        val minimum = AudioTrack.getMinBufferSize(rate, AudioFormat.CHANNEL_OUT_STEREO, AudioFormat.ENCODING_PCM_16BIT)
        val track = AudioTrack.Builder()
            .setAudioAttributes(AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_GAME).setContentType(AudioAttributes.CONTENT_TYPE_MUSIC).build())
            .setAudioFormat(AudioFormat.Builder().setSampleRate(rate).setChannelMask(AudioFormat.CHANNEL_OUT_STEREO).setEncoding(AudioFormat.ENCODING_PCM_16BIT).build())
            .setTransferMode(AudioTrack.MODE_STREAM)
            .setPerformanceMode(AudioTrack.PERFORMANCE_MODE_LOW_LATENCY)
            .setBufferSizeInBytes(maxOf(minimum, rate / 10 * 4))   // about 100 ms
            .build()
        track.play()
        val buffer = ByteArray(4096)
        while (true) {
            try {
                // Opening a pipe for reading waits for a writer; reading returns -1 when the last writer closes, then we wait again.
                FileInputStream(fifo).use { input ->
                    // The null device behind ALSA accepts data at any speed, so the pipe is the only thing that holds the program
                    // back. A deep pipe lets it run seconds ahead of the speakers and then stall in bursts; Firefox follows the
                    // audio clock for video, so that shows as lag in both. Keep the pipe at one page.
                    runCatching { Os.fcntlInt(input.fd, 1031 /* F_SETPIPE_SZ */, 4096) }
                    while (true) {
                        val n = input.read(buffer)
                        if (n < 0) break
                        if (n > 0) track.write(buffer, 0, n)
                    }
                }
            } catch (_: Exception) {
                Thread.sleep(500)
            }
        }
    }
}
