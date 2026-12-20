package dev.box

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.Service
import android.content.Context
import android.content.Intent
import android.os.Build
import android.os.IBinder

/**
 * Runs as a foreground service while the desktop is up. Without it MIUI classifies the app as a
 * previous app (oom adj ~700) the moment it leaves the foreground — and its freezer suspends every
 * thread (the desktop appears hung, the fps counter frozen) and later kills the process outright.
 * A foreground service keeps the app in the foreground adj class, so the freezer leaves it alone.
 */
class DesktopService : Service() {
    companion object {
        private const val CHANNEL = "box-desktop"
        private const val NOTIFICATION = 2

        fun start(c: Context) {
            if (Build.VERSION.SDK_INT >= 26) c.startForegroundService(Intent(c, DesktopService::class.java))
            else c.startService(Intent(c, DesktopService::class.java))
        }

        fun stop(c: Context) { c.stopService(Intent(c, DesktopService::class.java)) }
    }

    override fun onBind(i: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        val nm = getSystemService(NotificationManager::class.java)
        if (Build.VERSION.SDK_INT >= 26) {
            nm.createNotificationChannel(NotificationChannel(CHANNEL, "Box desktop", NotificationManager.IMPORTANCE_LOW))
        }
        startForeground(NOTIFICATION, Notification.Builder(this, CHANNEL)
            .setContentTitle("Box desktop is running")
            .setContentText("The Linux desktop keeps running in the background.")
            .setSmallIcon(android.R.drawable.ic_menu_compass)
            .build())
        return START_STICKY
    }
}