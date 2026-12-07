package com.safeband.parent

import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.UUID

/** Constants and parsing for docs/BLE_PROTOCOL.md (v1). */
object Protocol {
    private fun uuid(x: String) = UUID.fromString("5afeba4d-$x-4c2a-9a8e-0a1b2c3d4e5f")

    val SERVICE: UUID = uuid("0001")
    val COMMAND: UUID = uuid("0002")
    val STATUS: UUID = uuid("0003")
    val UPLOAD: UUID = uuid("0004")
    val INFO: UUID = uuid("0005")

    val BATTERY_SERVICE: UUID = UUID.fromString("0000180f-0000-1000-8000-00805f9b34fb")
    val BATTERY_LEVEL: UUID = UUID.fromString("00002a19-0000-1000-8000-00805f9b34fb")
    val CCCD: UUID = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb")

    const val MTU = 247

    // Command opcodes
    const val CMD_PLAY = 0x01
    const val CMD_STOP = 0x02
    const val CMD_SET_VOLUME = 0x03
    const val CMD_SET_LED = 0x04
    const val CMD_FIND_ME = 0x05
    const val CMD_DELETE_CLIP = 0x06
    const val CMD_GET_STATUS = 0x07
    const val CMD_TEST_BEEP = 0x08

    // Upload opcodes (reported in Status as 0x80 | op)
    const val UP_BEGIN = 0x01
    const val UP_DATA = 0x02
    const val UP_END = 0x03
    const val UP_ABORT = 0x04
    const val UPLOAD_FLAG = 0x80

    const val MAX_CLIPS = 32
    const val MAX_CLIP_BYTES = 512 * 1024
    const val CLIP_OUT_OF_RANGE = 31

    const val RESULT_OK = 0
    const val RESULT_NOT_FOUND = 8

    fun resultText(code: Int): String = when (code) {
        0 -> "تم"
        1 -> "طلب غير صالح"
        2 -> "الملف كبير جدًا"
        3 -> "لا توجد مساحة كافية في السوار"
        4 -> "خطأ في ترتيب البيانات"
        5 -> "فشل التحقق من الملف"
        6 -> "صيغة الصوت غير مدعومة (يجب WAV أحادي)"
        7 -> "خطأ في ذاكرة السوار"
        8 -> "لا يوجد تسجيل بهذا الرقم في السوار"
        9 -> "السوار مشغول"
        else -> "خطأ رقم $code"
    }

    fun le32(v: Int): ByteArray =
        ByteBuffer.allocate(4).order(ByteOrder.LITTLE_ENDIAN).putInt(v).array()
}

/** Status characteristic (16 bytes). */
data class BandStatus(
    val version: Int,
    val flags: Int,
    val playingClip: Int?,
    val volume: Int,
    val battery: Int?,
    val lastResult: Int,
    val lastOpcode: Int,
    val clipMask: Long,
    val uploadOffset: Long,
) {
    val playing get() = flags and 0x01 != 0
    val uploading get() = flags and 0x02 != 0
    val lowBattery get() = flags and 0x04 != 0
    val findMe get() = flags and 0x08 != 0
    val ledsForced get() = flags and 0x10 != 0

    fun hasClip(id: Int) = (clipMask shr id) and 1L == 1L

    companion object {
        fun parse(b: ByteArray): BandStatus? {
            if (b.size < 16) return null
            val bb = ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN)
            fun u8(i: Int) = b[i].toInt() and 0xFF
            return BandStatus(
                version = u8(0),
                flags = u8(1),
                playingClip = u8(2).takeIf { it != 0xFF },
                volume = u8(3),
                battery = u8(4).takeIf { it != 0xFF },
                lastResult = u8(5),
                lastOpcode = u8(6),
                clipMask = bb.getInt(8).toLong() and 0xFFFFFFFFL,
                uploadOffset = bb.getInt(12).toLong() and 0xFFFFFFFFL,
            )
        }
    }
}
