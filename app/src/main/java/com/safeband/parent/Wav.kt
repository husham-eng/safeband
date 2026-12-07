package com.safeband.parent

import java.nio.ByteBuffer
import java.nio.ByteOrder
import kotlin.math.abs
import kotlin.math.roundToInt

/**
 * Turns any PCM WAV (8/16-bit, mono or stereo, any rate) into what the band plays best:
 * 16 kHz, mono, 16-bit, louder (peak-normalised), at most [MAX_SECONDS] long.
 */
object Wav {
    const val RATE = 16_000
    const val MAX_SECONDS = 15

    class Pcm(val samples: ShortArray, val rate: Int)

    fun parse(bytes: ByteArray): Pcm {
        fun bad(): Nothing = throw BandError("الملف ليس WAV صالحًا (PCM)")
        if (bytes.size < 12 || String(bytes, 0, 4, Charsets.US_ASCII) != "RIFF" ||
            String(bytes, 8, 4, Charsets.US_ASCII) != "WAVE"
        ) bad()
        val bb = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
        var pos = 12
        var channels = 0
        var rate = 0
        var bits = 0
        var format = 0
        while (pos + 8 <= bytes.size) {
            val id = String(bytes, pos, 4, Charsets.US_ASCII)
            var size = bb.getInt(pos + 4).toLong() and 0xFFFFFFFFL
            val body = pos + 8
            if (id == "fmt ") {
                if (size < 16 || body + 16 > bytes.size) bad()
                format = bb.getShort(body).toInt() and 0xFFFF
                channels = bb.getShort(body + 2).toInt()
                rate = bb.getInt(body + 4)
                bits = bb.getShort(body + 14).toInt()
            } else if (id == "data") {
                // Some writers leave the size as 0 or -1 while streaming.
                if (size == 0L || body + size > bytes.size) size = (bytes.size - body).toLong()
                // 0xFFFE = WAVE_FORMAT_EXTENSIBLE, usually plain PCM too.
                if ((format != 1 && format != 0xFFFE) || channels !in 1..2 || rate !in 4000..96000) {
                    throw BandError("صيغة الصوت غير مدعومة. استخدم WAV بصيغة PCM")
                }
                return Pcm(decode(bytes, body, size.toInt(), channels, bits), rate)
            }
            pos = body + size.toInt() + (size.toInt() and 1)
        }
        bad()
    }

    private fun decode(b: ByteArray, start: Int, len: Int, channels: Int, bits: Int): ShortArray {
        val bytesPerSample = when (bits) {
            8 -> 1
            16 -> 2
            else -> throw BandError("يجب أن يكون الصوت 8 أو 16 بت")
        }
        val frame = bytesPerSample * channels
        val n = len / frame
        val bb = ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN)
        return ShortArray(n) { i ->
            var sum = 0
            for (c in 0 until channels) {
                val p = start + i * frame + c * bytesPerSample
                sum += if (bits == 8) ((b[p].toInt() and 0xFF) - 128) shl 8 else bb.getShort(p).toInt()
            }
            (sum / channels).toShort()
        }
    }

    /** Linear resampling, loudness normalisation and trimming. */
    fun prepare(pcm: Pcm): ByteArray {
        var s = pcm.samples
        if (pcm.rate != RATE) {
            val ratio = pcm.rate.toDouble() / RATE
            val outN = (s.size / ratio).toInt()
            val src = s
            s = ShortArray(outN) { i ->
                val x = i * ratio
                val i0 = x.toInt().coerceAtMost(src.size - 1)
                val i1 = (i0 + 1).coerceAtMost(src.size - 1)
                val f = x - i0
                (src[i0] * (1 - f) + src[i1] * f).roundToInt().toShort()
            }
        }
        if (s.size > RATE * MAX_SECONDS) s = s.copyOf(RATE * MAX_SECONDS)
        s = trimSilence(s)
        val peak = s.maxOfOrNull { abs(it.toInt()) } ?: 0
        if (peak in 1..29000) {
            val gain = minOf(29000.0 / peak, 8.0)
            for (i in s.indices) s[i] = (s[i] * gain).roundToInt().coerceIn(-32768, 32767).toShort()
        }
        return encode(s, RATE)
    }

    private fun trimSilence(s: ShortArray): ShortArray {
        val threshold = 600
        val first = s.indexOfFirst { abs(it.toInt()) > threshold }
        if (first < 0) return s
        val last = s.indexOfLast { abs(it.toInt()) > threshold }
        val pad = RATE / 10
        return s.copyOfRange((first - pad).coerceAtLeast(0), (last + pad).coerceAtMost(s.size))
    }

    fun encode(samples: ShortArray, rate: Int): ByteArray {
        val dataLen = samples.size * 2
        val bb = ByteBuffer.allocate(44 + dataLen).order(ByteOrder.LITTLE_ENDIAN)
        bb.put("RIFF".toByteArray(Charsets.US_ASCII)).putInt(36 + dataLen)
        bb.put("WAVE".toByteArray(Charsets.US_ASCII))
        bb.put("fmt ".toByteArray(Charsets.US_ASCII)).putInt(16)
        bb.putShort(1).putShort(1).putInt(rate).putInt(rate * 2).putShort(2).putShort(16)
        bb.put("data".toByteArray(Charsets.US_ASCII)).putInt(dataLen)
        for (v in samples) bb.putShort(v)
        return bb.array()
    }

    fun seconds(wav: ByteArray): Double = (wav.size - 44).coerceAtLeast(0) / (RATE * 2.0)
}
