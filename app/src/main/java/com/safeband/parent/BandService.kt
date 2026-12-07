package com.safeband.parent

import android.app.PendingIntent
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.os.Build
import androidx.core.app.NotificationCompat
import androidx.core.app.NotificationManagerCompat
import androidx.core.app.ServiceCompat
import androidx.core.content.ContextCompat
import androidx.lifecycle.LifecycleService
import androidx.lifecycle.lifecycleScope
import kotlinx.coroutines.launch

/**
 * Foreground service that keeps the Bluetooth link (and the out-of-range alarm)
 * alive while the phone is in the parent's pocket with the screen off.
 */
class BandService : LifecycleService() {
    companion object {
        const val ACTION_SILENCE = "com.safeband.parent.SILENCE"
        const val ACTION_STOP = "com.safeband.parent.STOP"
        private const val NOTIFICATION_ID = 1

        fun start(c: Context) = ContextCompat.startForegroundService(c, Intent(c, BandService::class.java))
        fun stop(c: Context) = c.stopService(Intent(c, BandService::class.java))
    }

    override fun onCreate() {
        super.onCreate()
        BandClient.init(this)
        Alerter.createChannels(this)
        goForeground(BandClient.state.value)
        lifecycleScope.launch {
            BandClient.state.collect { s ->
                Alerter.evaluate(this@BandService, s)
                runCatching { NotificationManagerCompat.from(this@BandService).notify(NOTIFICATION_ID, notification(s)) }
            }
        }
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        super.onStartCommand(intent, flags, startId)
        goForeground(BandClient.state.value)
        when (intent?.action) {
            ACTION_SILENCE -> Alerter.silence(this)
            ACTION_STOP -> {
                BandClient.disconnect()
                Alerter.silence(this)
                stopSelf()
            }
            else -> BandClient.connectSaved()
        }
        return START_STICKY
    }

    override fun onDestroy() {
        Alerter.silence(this)
        super.onDestroy()
    }

    private fun goForeground(s: BandState) {
        val type = if (Build.VERSION.SDK_INT >= 29) ServiceInfo.FOREGROUND_SERVICE_TYPE_CONNECTED_DEVICE else 0
        ServiceCompat.startForeground(this, NOTIFICATION_ID, notification(s), type)
    }

    private fun notification(s: BandState): android.app.Notification {
        val open = PendingIntent.getActivity(
            this, 0, Intent(this, MainActivity::class.java),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT,
        )
        val stop = PendingIntent.getService(
            this, 2, Intent(this, BandService::class.java).setAction(ACTION_STOP),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT,
        )
        val text = when (s.link) {
            Link.READY -> "متصل" + (s.battery?.let { " • البطارية $it%" } ?: "") + (s.rssi?.let { " • الإشارة $it dBm" } ?: "")
            Link.CONNECTING -> "جارٍ الاتصال بالسوار…"
            Link.PAIRING -> "أدخل رقم PIN الخاص بالسوار"
            Link.LOST -> "السوار خارج النطاق! جارٍ إعادة الاتصال…"
            Link.IDLE -> "غير متصل"
        }
        return NotificationCompat.Builder(this, Alerter.CHANNEL_SERVICE)
            .setSmallIcon(R.drawable.ic_band)
            .setContentTitle(s.name ?: "سوار الأمان")
            .setContentText(text)
            .setOngoing(true)
            .setOnlyAlertOnce(true)
            .setContentIntent(open)
            .addAction(0, "قطع الاتصال", stop)
            .build()
    }
}
