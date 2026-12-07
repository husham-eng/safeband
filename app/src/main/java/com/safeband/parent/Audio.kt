package com.safeband.parent

import android.annotation.SuppressLint
import android.content.Context
import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioRecord
import android.media.AudioTrack
import android.media.MediaRecorder
import android.speech.tts.TextToSpeech
import android.speech.tts.UtteranceProgressListener
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.isActive
import kotlinx.coroutines.withContext
import kotlinx.coroutines.withTimeout
import java.io.ByteArrayOutputStream
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.Locale

/** Records the parent's voice from the microphone at 16 kHz mono 16-bit. */
class VoiceRecorder {
    @Volatile private var running = false

    fun stop() {
        running = false
    }

    /** Records until [stop] or [Wav.MAX_SECONDS]; [onLevel] gets 0..1 and elapsed seconds. */
    @SuppressLint("MissingPermission")
    suspend fun record(onLevel: (Float, Double) -> Unit): ByteArray = withContext(Dispatchers.IO) {
        val min = AudioRecord.getMinBufferSize(Wav.RATE, AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_16BIT)
        val rec = AudioRecord(
            MediaRecorder.AudioSource.MIC, Wav.RATE, AudioFormat.CHANNEL_IN_MONO,
            AudioFormat.ENCODING_PCM_16BIT, maxOf(min, Wav.RATE),
        )
        if (rec.state != AudioRecord.STATE_INITIALIZED) {
            rec.release()
            throw BandError("تعذر تشغيل الميكروفون")
        }
        val out = ByteArrayOutputStream()
        val buf = ShortArray(Wav.RATE / 10)
        val bytes = ByteBuffer.allocate(buf.size * 2).order(ByteOrder.LITTLE_ENDIAN)
        running = true
        var total = 0
        try {
            rec.startRecording()
            while (running && isActive && total < Wav.RATE * Wav.MAX_SECONDS) {
                val n = rec.read(buf, 0, buf.size)
                if (n <= 0) continue
                bytes.clear()
                var peak = 0
                for (i in 0 until n) {
                    bytes.putShort(buf[i])
                    peak = maxOf(peak, kotlin.math.abs(buf[i].toInt()))
                }
                out.write(bytes.array(), 0, n * 2)
                total += n
                withContext(Dispatchers.Main) { onLevel(peak / 32768f, total / Wav.RATE.toDouble()) }
            }
        } finally {
            running = false
            runCatching { rec.stop() }
            rec.release()
        }
        val raw = out.toByteArray()
        val samples = ShortArray(raw.size / 2)
        ByteBuffer.wrap(raw).order(ByteOrder.LITTLE_ENDIAN).asShortBuffer().get(samples)
        Wav.prepare(Wav.Pcm(samples, Wav.RATE))
    }
}

/** Plays a 16-bit mono WAV on the phone so the parent can listen before sending. */
object Preview {
    private var track: AudioTrack? = null

    fun play(wav: ByteArray) {
        stop()
        val pcm = runCatching { Wav.parse(wav) }.getOrNull() ?: return
        if (pcm.samples.isEmpty()) return
        val t = AudioTrack.Builder()
            .setAudioAttributes(AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_MEDIA).build())
            .setAudioFormat(
                AudioFormat.Builder().setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                    .setSampleRate(pcm.rate).setChannelMask(AudioFormat.CHANNEL_OUT_MONO).build(),
            )
            .setBufferSizeInBytes(pcm.samples.size * 2)
            .setTransferMode(AudioTrack.MODE_STATIC)
            .build()
        t.write(pcm.samples, 0, pcm.samples.size)
        t.play()
        track = t
    }

    fun stop() {
        track?.let { runCatching { it.stop() }; it.release() }
        track = null
    }
}

/** Makes a clip from text with the phone's text-to-speech (Arabic voice if installed). */
object Speech {
    suspend fun synthesize(context: Context, text: String): ByteArray {
        val ready = CompletableDeferred<Int>()
        val tts = TextToSpeech(context.applicationContext) { ready.complete(it) }
        try {
            withTimeout(10_000) { ready.await() }.let {
                if (it != TextToSpeech.SUCCESS) throw BandError("محرك تحويل النص إلى كلام غير متوفر")
            }
            val lang = tts.setLanguage(Locale("ar"))
            if (lang == TextToSpeech.LANG_MISSING_DATA || lang == TextToSpeech.LANG_NOT_SUPPORTED) {
                throw BandError("الصوت العربي غير مثبت. ثبّت \"Speech Services by Google\" وحمّل اللغة العربية")
            }
            val file = File(context.cacheDir, "tts.wav")
            file.delete()
            val done = CompletableDeferred<Boolean>()
            tts.setOnUtteranceProgressListener(object : UtteranceProgressListener() {
                override fun onStart(utteranceId: String?) {}
                override fun onDone(utteranceId: String?) {
                    done.complete(true)
                }

                @Deprecated("Deprecated in Java")
                override fun onError(utteranceId: String?) {
                    done.complete(false)
                }

                override fun onError(utteranceId: String?, errorCode: Int) {
                    done.complete(false)
                }
            })
            if (tts.synthesizeToFile(text, null, file, "clip") != TextToSpeech.SUCCESS) {
                throw BandError("تعذر توليد الصوت")
            }
            if (!withTimeout(30_000) { done.await() }) throw BandError("تعذر توليد الصوت")
            val bytes = withContext(Dispatchers.IO) { file.readBytes() }
            return withContext(Dispatchers.Default) { Wav.prepare(Wav.parse(bytes)) }
        } finally {
            tts.shutdown()
        }
    }
}
