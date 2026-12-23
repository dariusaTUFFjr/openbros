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
import android.os.Handler
import android.os.IBinder
import android.os.Looper

/**
 * Foreground keep-alive service running in the `:recomp` process while Battle Brothers is live
 * (ported from OpenWSE2 `GameKeepAliveService.kt`). Prevents Android from terminating the 4 GiB
 * GuestArena process the moment the user switches apps briefly.
 */
class GameKeepAliveService : Service() {

    override fun attachBaseContext(newBase: Context) {
        super.attachBaseContext(AppLanguage.wrap(newBase))
    }

    // If the process ends while the player swipes the game away, Android starts this service again, only to
    // tell it about the swipe: `onStartCommand` is not called then, and the notification is back.
    override fun onCreate() {
        super.onCreate()
        Handler(Looper.getMainLooper()).postDelayed(::stopWithoutGame, 1000)
    }

    override fun onTaskRemoved(rootIntent: Intent?) = stopWithoutGame()

    private fun stopWithoutGame() {
        if (RecompGameActivity.openScreens.get() > 0) return
        stopForeground(STOP_FOREGROUND_REMOVE)
        stopSelf()
    }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        val manager = getSystemService(NotificationManager::class.java)
        manager.createNotificationChannel(
            NotificationChannel(
                CHANNEL,
                "Running game",
                NotificationManager.IMPORTANCE_LOW
            )
        )
        val notification = Notification.Builder(this, CHANNEL)
            .setSmallIcon(R.drawable.ic_shield)
            .setContentTitle("OpenBros is running")
            .setContentText("Keeping your game in memory")
            .setOngoing(true)
            .setContentIntent(packageManager.getLaunchIntentForPackage(packageName)?.let {
                PendingIntent.getActivity(this, 0, it, PendingIntent.FLAG_IMMUTABLE)
            })
            .build()
        try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.UPSIDE_DOWN_CAKE) {
                startForeground(ID, notification, ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE)
            } else {
                startForeground(ID, notification)
            }
        } catch (_: Exception) {
            stopSelf()
        }
        // Android may restart the service alone after a crash: there is no game to keep then.
        stopWithoutGame()
        return START_NOT_STICKY
    }

    companion object {
        private const val CHANNEL = "openbros_game_running"
        private const val ID = 5101

        fun start(context: Context) {
            try {
                context.startForegroundService(Intent(context, GameKeepAliveService::class.java))
            } catch (_: Exception) {
            }
        }

        fun stop(context: Context) {
            context.stopService(Intent(context, GameKeepAliveService::class.java))
        }
    }
}
