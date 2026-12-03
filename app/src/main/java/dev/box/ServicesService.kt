package dev.box

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.Service
import android.content.Context
import android.content.Intent
import android.os.Build
import android.os.IBinder
import java.io.File

/**
 * Keeps the service supervisor (boxd) running inside the Linux system while the app is in the background.
 * Android shows a notification for as long as it runs; stopping it shuts the Linux services down first.
 */
class ServicesService : Service() {
    private var daemon: Process? = null

    override fun onBind(i: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        if (intent?.action == STOP) { stopDaemon(); stopForeground(true); stopSelf(); return START_NOT_STICKY }
        startForeground(1, notification())
        if (daemon?.isAlive != true) startDaemon()
        return START_STICKY
    }

    override fun onDestroy() { stopDaemon(); super.onDestroy() }

    private fun notification(): Notification {
        val nm = getSystemService(NotificationManager::class.java)
        if (Build.VERSION.SDK_INT >= 26) nm.createNotificationChannel(NotificationChannel(CHANNEL, "Linux services", NotificationManager.IMPORTANCE_LOW))
        val b = if (Build.VERSION.SDK_INT >= 26) Notification.Builder(this, CHANNEL) else @Suppress("DEPRECATION") Notification.Builder(this)
        val open = android.app.PendingIntent.getActivity(this, 0, Intent(this, MainActivity::class.java), android.app.PendingIntent.FLAG_IMMUTABLE)
        val stop = android.app.PendingIntent.getService(this, 1, Intent(this, ServicesService::class.java).setAction(STOP), android.app.PendingIntent.FLAG_IMMUTABLE)
        return b.setContentTitle("Box services running").setContentText("Linux services are kept alive in the background")
            .setSmallIcon(android.R.drawable.stat_sys_data_bluetooth).setOngoing(true).setContentIntent(open)
            .addAction(Notification.Action.Builder(null, "Stop", stop).build()).build()
    }

    private fun startDaemon() {
        val root = Guest.rootfs(this)
        if (!File(root, "bin").exists() && !File(root, "usr").exists()) { stopSelf(); return }
        writeWrappers(root)
        File(root, "run/boxd").mkdirs(); File(root, "var/log/boxd").mkdirs()
        val p = Guest.process(this, "exec /nb/libboxd.so daemon").start()
        p.outputStream.close()
        daemon = p
        running = true
        Thread {
            // The daemon's own messages go to a file in the system so they can be read with `cat`.
            val log = File(root, "var/log/boxd.out")
            p.inputStream.bufferedReader().forEachLine { runCatching { log.appendText(it + "\n") } }
            p.waitFor()
            running = false
        }.start()
    }

    private fun stopDaemon() {
        val p = daemon ?: return
        // Ask for a clean shutdown (stops every service), then make sure.
        runCatching { Guest.process(this, "/nb/libboxd.so systemctl poweroff").start().waitFor() }
        Thread.sleep(300)
        p.destroy()
        daemon = null
        running = false
    }

    companion object {
        const val STOP = "dev.box.STOP_SERVICES"
        private const val CHANNEL = "services"
        @Volatile var running = false

        /** `systemctl` and `journalctl` inside the Linux system; they are boxd called by another name. */
        fun writeWrappers(root: File) {
            val bin = File(root, "usr/local/bin").apply { mkdirs() }
            for (n in listOf("systemctl", "journalctl")) {
                val f = File(bin, n)
                f.writeText("#!/bin/sh\nexec /nb/libboxd.so $n \"\$@\"\n")
                f.setExecutable(true, false)
            }
        }

        fun start(c: Context) {
            val i = Intent(c, ServicesService::class.java)
            if (Build.VERSION.SDK_INT >= 26) c.startForegroundService(i) else c.startService(i)
        }

        fun stop(c: Context) { c.startService(Intent(c, ServicesService::class.java).setAction(STOP)) }
    }
}
