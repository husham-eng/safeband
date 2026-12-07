package com.safeband.parent

import android.content.Context
import android.content.SharedPreferences

/** Small settings store: the paired band, alarm options and the text shown on each clip button. */
object Prefs {
    private fun p(c: Context): SharedPreferences =
        c.applicationContext.getSharedPreferences("safeband", Context.MODE_PRIVATE)

    /** Buttons shown in the app: clip ids 0..9 (clip 31 has its own card). */
    const val BUTTON_COUNT = 10

    private val defaultLabels = mapOf(
        0 to "أنا أراك، لا تذهب بعيدًا",
        1 to "لا تتشاجر مع الأطفال",
        2 to "تعالَ إليّ الآن",
        3 to "اشرب ماءً",
        4 to "حان وقت العودة إلى البيت",
        5 to "أحسنت، أنا فخور بك",
        Protocol.CLIP_OUT_OF_RANGE to "ارجع إلى بابا/ماما، أنت بعيد",
    )

    fun bandAddress(c: Context): String? = p(c).getString("address", null)
    fun bandName(c: Context): String? = p(c).getString("name", null)

    fun saveBand(c: Context, address: String, name: String?) =
        p(c).edit().putString("address", address).putString("name", name).apply()

    fun clearBand(c: Context) = p(c).edit().remove("address").remove("name").apply()

    fun label(c: Context, id: Int): String =
        p(c).getString("label_$id", null) ?: defaultLabels[id] ?: "رسالة ${id + 1}"

    fun setLabel(c: Context, id: Int, text: String) =
        p(c).edit().putString("label_$id", text.trim()).apply()

    /** RSSI (dBm) under which the signal counts as weak. */
    fun rssiThreshold(c: Context): Int = p(c).getInt("rssi_threshold", -85)
    fun setRssiThreshold(c: Context, v: Int) = p(c).edit().putInt("rssi_threshold", v).apply()

    fun weakSignalAlarm(c: Context): Boolean = p(c).getBoolean("weak_alarm", true)
    fun setWeakSignalAlarm(c: Context, v: Boolean) = p(c).edit().putBoolean("weak_alarm", v).apply()

    fun alarmSound(c: Context): Boolean = p(c).getBoolean("alarm_sound", true)
    fun setAlarmSound(c: Context, v: Boolean) = p(c).edit().putBoolean("alarm_sound", v).apply()
}
