package com.safeband.parent

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class ProtocolTest {
    @Test
    fun parsesStatus() {
        val raw = byteArrayOf(1, 0x05, 2, 80, 0xFF.toByte(), 8, 0x01, 0, 0x03, 0, 0, 0x80.toByte(), 0x10, 0, 0, 0)
        val s = BandStatus.parse(raw)!!
        assertEquals(1, s.version)
        assertTrue(s.playing)
        assertTrue(s.lowBattery)
        assertFalse(s.uploading)
        assertEquals(2, s.playingClip)
        assertEquals(80, s.volume)
        assertEquals(null, s.battery)
        assertEquals(Protocol.RESULT_NOT_FOUND, s.lastResult)
        assertTrue(s.hasClip(0))
        assertTrue(s.hasClip(1))
        assertFalse(s.hasClip(2))
        assertTrue(s.hasClip(31))
        assertEquals(16L, s.uploadOffset)
    }

    @Test
    fun wavRoundTripAndResample() {
        // 0.5 s stereo 44.1 kHz sine-ish signal
        val n = 22050
        val stereo = ShortArray(n * 2) { i -> (((i / 2) % 100) * 100 - 5000).toShort() }
        val bb = java.nio.ByteBuffer.allocate(44 + stereo.size * 2).order(java.nio.ByteOrder.LITTLE_ENDIAN)
        bb.put("RIFF".toByteArray()).putInt(36 + stereo.size * 2).put("WAVE".toByteArray())
        bb.put("fmt ".toByteArray()).putInt(16).putShort(1).putShort(2).putInt(44100).putInt(44100 * 4)
            .putShort(4).putShort(16)
        bb.put("data".toByteArray()).putInt(stereo.size * 2)
        stereo.forEach { bb.putShort(it) }

        val pcm = Wav.parse(bb.array())
        assertEquals(44100, pcm.rate)
        assertEquals(n, pcm.samples.size)

        val out = Wav.prepare(pcm)
        val back = Wav.parse(out)
        assertEquals(Wav.RATE, back.rate)
        assertTrue(back.samples.size in 7900..8100)
        assertTrue(out.size <= Protocol.MAX_CLIP_BYTES)
    }
}
