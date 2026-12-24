package org.openbros.android

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.os.Build
import android.os.IBinder
import android.os.PowerManager

/**
 * Keeps an import of the game going while the launcher is in the background or the screen is off (adapted from
 * OpenWSE2 `R4ForegroundService`).
 */
class PrepForegroundService : Service() {

    private var wakeLock: PowerManager.WakeLock? = null

    override fun attachBaseContext(newBase: Context) {
        super.attachBaseContext(AppLanguage.wrap(newBase))
    }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        if (intent?.action == ACTION_STOP) {
            onStopRequested?.invoke()
            stopSelf()
            return START_NOT_STICKY
        }
        val status = intent?.getStringExtra(EXTRA_STATUS) ?: "Preparing the game..."
        val notification = buildProgressNotification(this, status)
        try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.UPSIDE_DOWN_CAKE) {
                startForeground(PROGRESS_ID, notification, ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE)
            } else {
                startForeground(PROGRESS_ID, notification)
            }
        } catch (_: Exception) {
            stopSelf()
            return START_NOT_STICKY
        }
        inForeground = true
        if (!wanted) { // the work was done before Android started this
            stopSelf()
            return START_NOT_STICKY
        }
        if (wakeLock == null) {
            val pm = getSystemService(Context.POWER_SERVICE) as PowerManager
            wakeLock = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "openbros:import").apply {
                setReferenceCounted(false)
                acquire(WAKE_LOCK_LIMIT_MS)
            }
        }
        return START_NOT_STICKY
    }

    override fun onDestroy() {
        inForeground = false
        wakeLock?.let { if (it.isHeld) it.release() }
        wakeLock = null
        stopForeground(STOP_FOREGROUND_REMOVE)
        super.onDestroy()
    }

    companion object {
        private const val CHANNEL_PROGRESS = "openbros_prep_progress"
        private const val PROGRESS_ID = 5001
        private const val ACTION_STOP = "org.openbros.android.action.PREP_STOP"
        private const val EXTRA_STATUS = "status"
        private const val WAKE_LOCK_LIMIT_MS = 2L * 60 * 60 * 1000

        @Volatile var onStopRequested: (() -> Unit)? = null

        // Main thread. Android ends an app that stops such a service before it has shown its notification.
        private var wanted = false
        private var inForeground = false

        fun start(context: Context, status: String) {
            ensureChannel(context)
            wanted = true
            runCatching {
                context.startForegroundService(
                    Intent(context, PrepForegroundService::class.java).putExtra(EXTRA_STATUS, status)
                )
            }
        }

        fun updateProgress(context: Context, status: String) {
            ensureChannel(context)
            context.getSystemService(NotificationManager::class.java)
                .notify(PROGRESS_ID, buildProgressNotification(context, status))
        }

        fun stop(context: Context) {
            wanted = false
            if (inForeground) context.stopService(Intent(context, PrepForegroundService::class.java))
            context.getSystemService(NotificationManager::class.java).cancel(PROGRESS_ID)
        }

        private fun ensureChannel(context: Context) {
            context.getSystemService(NotificationManager::class.java).createNotificationChannel(
                NotificationChannel(
                    CHANNEL_PROGRESS,
                    "Game import",
                    NotificationManager.IMPORTANCE_LOW
                )
            )
        }

        private fun buildProgressNotification(context: Context, status: String): Notification {
            ensureChannel(context)
            val stopIntent = PendingIntent.getService(
                context,
                1,
                Intent(context, PrepForegroundService::class.java).setAction(ACTION_STOP),
                PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT
            )
            val openIntent = PendingIntent.getActivity(
                context,
                2,
                Intent(context, OpenBrosLauncherActivity::class.java),
                PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT
            )
            return Notification.Builder(context, CHANNEL_PROGRESS)
                .setSmallIcon(R.drawable.ic_shield)
                .setContentTitle("OpenBros is importing the game")
                .setContentText(status)
                .setContentIntent(openIntent)
                .addAction(
                    Notification.Action.Builder(null, "Stop", stopIntent).build()
                )
                .setOngoing(true)
                .build()
        }
    }
}
