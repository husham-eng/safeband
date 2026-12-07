package com.safeband.parent

import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.Context
import android.content.Intent
import android.media.AudioAttributes
import android.media.MediaPlayer
import android.media.RingtoneManager
import android.os.Build
import android.os.VibrationEffect
import android.os.Vibrator
import android.os.VibratorManager
import androidx.core.app.NotificationCompat
import androidx.core.app.NotificationManagerCompat
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow

/** Vibrates and rings the parent's phone when the band goes out of range. */
object Alerter {
    const val CHANNEL_ALARM = "alarm"
    const val CHANNEL_SERVICE = "service"
    private const val ALARM_ID = 2

    private val _reason = MutableStateFlow<String?>(null)
    /** Why the alarm is ringing now, or null. */
    val reason: StateFlow<String?> = _reason.asStateFlow()

    private var silencedFor: String? = null
    private var player: MediaPlayer? = null

    fun createChannels(c: Context) {
        if (Build.VERSION.SDK_INT < 26) return
        val nm = c.getSystemService(NotificationManager::class.java)
        nm.createNotificationChannel(
            NotificationChannel(CHANNEL_SERVICE, "اتصال السوار", NotificationManager.IMPORTANCE_LOW).apply {
                description = "يبقي الاتصال بالسوار يعمل في الخلفية"
            },
        )
        nm.createNotificationChannel(
            NotificationChannel(CHANNEL_ALARM, "تنبيه الابتعاد", NotificationManager.IMPORTANCE_HIGH).apply {
                description = "عندما يخرج الطفل عن نطاق البلوتوث"
                setSound(null, null) // the app plays its own looping alarm
                enableVibration(false) // and vibrates itself
            },
        )
    }

    /** Called on every state change. */
    fun evaluate(c: Context, s: BandState) {
        val why = when {
            s.link == Link.LOST -> "انقطع الاتصال بالسوار! الطفل خارج النطاق"
            s.link == Link.READY && s.weak && Prefs.weakSignalAlarm(c) -> "إشارة السوار ضعيفة، الطفل يبتعد"
            else -> null
        }
        if (why == null) {
            silencedFor = null
            stop(c)
            return
        }
        if (why == silencedFor || why == _reason.value) return
        start(c, why)
    }

    /** Stops the sound and vibration until the situation changes. */
    fun silence(c: Context) {
        silencedFor = _reason.value
        stop(c)
    }

    private fun start(c: Context, why: String) {
        stopSoundAndVibration()
        _reason.value = why
        vibrator(c).vibrate(
            VibrationEffect.createWaveform(longArrayOf(0, 900, 500), 0),
            AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_ALARM).build(),
        )
        if (Prefs.alarmSound(c)) {
            val uri = RingtoneManager.getDefaultUri(RingtoneManager.TYPE_ALARM)
                ?: RingtoneManager.getDefaultUri(RingtoneManager.TYPE_NOTIFICATION)
            player = runCatching {
                MediaPlayer().apply {
                    setAudioAttributes(AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_ALARM).build())
                    setDataSource(c, uri)
                    isLooping = true
                    prepare()
                    start()
                }
            }.getOrNull()
        }
        showNotification(c, why)
    }

    private fun stop(c: Context) {
        stopSoundAndVibration()
        _reason.value = null
        NotificationManagerCompat.from(c).cancel(ALARM_ID)
    }

    private fun stopSoundAndVibration() {
        player?.let { runCatching { it.stop() }; it.release() }
        player = null
        // Vibrator is fetched lazily; cancel through the last context we saw.
        lastVibrator?.cancel()
    }

    private var lastVibrator: Vibrator? = null

    private fun vibrator(c: Context): Vibrator {
        val v = if (Build.VERSION.SDK_INT >= 31) {
            c.getSystemService(VibratorManager::class.java).defaultVibrator
        } else {
            @Suppress("DEPRECATION")
            c.getSystemService(Vibrator::class.java)
        }
        lastVibrator = v
        return v
    }

    private fun showNotification(c: Context, why: String) {
        val open = PendingIntent.getActivity(
            c, 0, Intent(c, MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT,
        )
        val silence = PendingIntent.getService(
            c, 1, Intent(c, BandService::class.java).setAction(BandService.ACTION_SILENCE),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT,
        )
        val n = NotificationCompat.Builder(c, CHANNEL_ALARM)
            .setSmallIcon(R.drawable.ic_band)
            .setContentTitle("تنبيه سوار الأمان")
            .setContentText(why)
            .setPriority(NotificationCompat.PRIORITY_MAX)
            .setCategory(NotificationCompat.CATEGORY_ALARM)
            .setContentIntent(open)
            .addAction(0, "إيقاف التنبيه", silence)
            .setOngoing(true)
            .build()
        runCatching { NotificationManagerCompat.from(c).notify(ALARM_ID, n) }
    }
}
