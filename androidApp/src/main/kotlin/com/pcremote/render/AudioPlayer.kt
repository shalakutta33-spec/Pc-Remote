package com.pcremote.render

import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioTrack
import android.os.Build

/**
 * Low-latency PCM playback for the server's WASAPI loopback stream.
 * Configured by an AUDIO_CONFIG packet (sample rate / channels / bits).
 */
class AudioPlayer {
    @Volatile private var track: AudioTrack? = null
    private var sampleRate = 48000
    private var channels = 2
    private var bits = 16

    fun configure(sr: Int, ch: Int, b: Int) {
        if (sr > 0) sampleRate = sr
        if (ch in 1..2) channels = ch
        if (b == 8 || b == 16 || b == 32) bits = b
        rebuild()
    }

    private fun rebuild() {
        release()
        val chMask = if (channels == 1) AudioFormat.CHANNEL_OUT_MONO else AudioFormat.CHANNEL_OUT_STEREO
        val enc = when (bits) {
            8 -> AudioFormat.ENCODING_PCM_8BIT
            32 -> AudioFormat.ENCODING_PCM_FLOAT
            else -> AudioFormat.ENCODING_PCM_16BIT
        }
        val fmt = AudioFormat.Builder()
            .setSampleRate(sampleRate)
            .setChannelMask(chMask)
            .setEncoding(enc)
            .build()
        val attrs = AudioAttributes.Builder()
            .setUsage(AudioAttributes.USAGE_MEDIA)
            .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
            .build()
        val bufSize = AudioTrack.getMinBufferSize(sampleRate, chMask, enc).coerceAtLeast(4096)
        val t = AudioTrack(attrs, fmt, bufSize, AudioTrack.MODE_STREAM, 0)
        t.play()
        track = t
    }

    fun play(pcm: ByteArray) {
        val t = track ?: return
        if (bits == 32) {
            // treat as float32
            val floats = FloatArray(pcm.size / 4)
            var i = 0
            var off = 0
            while (off + 4 <= pcm.size) {
                val bits = ((pcm[off].toInt() and 0xFF)) or
                           ((pcm[off + 1].toInt() and 0xFF) shl 8) or
                           ((pcm[off + 2].toInt() and 0xFF) shl 16) or
                           ((pcm[off + 3].toInt() and 0xFF) shl 24)
                floats[i++] = Float.fromBits(bits)
                off += 4
            }
            t.write(floats, 0, i, AudioTrack.WRITE_BLOCKING)
        } else {
            t.write(pcm, 0, pcm.size)
        }
    }

    fun release() {
        try { track?.stop() } catch (_: Throwable) {}
        try { track?.release() } catch (_: Throwable) {}
        track = null
    }
}