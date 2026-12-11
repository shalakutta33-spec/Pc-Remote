package com.pcremote.render

import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaCodecList
import android.media.MediaFormat
import android.os.Build
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import java.nio.ByteBuffer

/**
 * Hardware decoder straight into a Surface.
 *
 * The decoder is created for the codec the host is sending (H.264, HEVC or
 * AV1), configured for low latency where the platform supports it, and fed
 * whole access units. AV1 access units carry a twelve byte header that has
 * to come off before the data reaches the decoder.
 */
class RemoteRenderer(private val surfaceView: SurfaceView) {

    @Volatile private var codec: MediaCodec? = null
    private var surface: Surface? = null

    private var started = false
    private var mime = MediaFormat.MIMETYPE_VIDEO_AVC
    private var csd: ByteArray? = null
    private var vw = 0
    private var vh = 0
    private var cfgCodec = -1

    private val lock = Any()

    /** Called with the decoder's video size so the view can aspect-fit. */
    var onVideoSize: ((Int, Int) -> Unit)? = null

    /** Called on decode errors so the UI can show them. */
    var onError: ((String) -> Unit)? = null

    /** The context the renderer runs in. */
    val context: android.content.Context get() = surfaceView.context

    init {
        surfaceView.holder.addCallback(object : SurfaceHolder.Callback {
            override fun surfaceCreated(h: SurfaceHolder) {
                synchronized(lock) {
                    surface = h.surface
                    android.util.Log.e("PCRemote", "RR surfaceCreated valid=" + (surface?.isValid == true))
                    maybeStart()
                }
            }

            override fun surfaceChanged(h: SurfaceHolder, format: Int, w: Int, hh: Int) {}

            override fun surfaceDestroyed(h: SurfaceHolder) {
                synchronized(lock) {
                    android.util.Log.e("PCRemote", "RR surfaceDestroyed")
                    releaseCodec()
                    surface = null
                }
            }
        })
    }

    fun start() {
        synchronized(lock) {
            started = true
            // The SurfaceView may have created its surface before we registered
            // the callback (common on a re-inflated view). Grab it now so the
            // decoder can be built instead of waiting for a callback that has
            // already fired.
            if (surface == null) {
                try {
                    val s = surfaceView.holder.surface
                    if (s != null && s.isValid) surface = s
                } catch (_: Throwable) {}
            }
            maybeStart()
        }
    }

    fun stop() {
        synchronized(lock) {
            started = false
            releaseCodec()
        }
    }

    /**
     * Stream geometry and codec-specific data. The host link does not send a
     * configuration message, so this is optional: when the size is unknown the
     * decoder takes it from the bitstream.
     */
    fun configure(width: Int, height: Int, codecId: Int, csdData: ByteArray?) {
        var sizeChanged = false
        synchronized(lock) {
            if (width > 0 && height > 0 && (width != vw || height != vh)) {
                vw = width
                vh = height
                sizeChanged = true
            }
            if (codecId >= 0 && codecId != cfgCodec) {
                cfgCodec = codecId
                mime = mimeFor(codecId)
                sizeChanged = true
            }
            if (csdData != null && csdData.isNotEmpty()) {
                if (csd == null || !csd!!.contentEquals(csdData)) {
                    csd = csdData
                    sizeChanged = true
                }
            }
            if (sizeChanged) {
                releaseCodec()
                maybeStart()
            }
        }
        if (width > 0 && height > 0) onVideoSize?.invoke(width, height)
    }

    /**
     * Switch codec while the session is running. The decoder is rebuilt and
     * the host is asked for a fresh keyframe by the caller.
     */
    fun setCodec(codecId: Int) {
        synchronized(lock) {
            if (codecId == cfgCodec) return
            cfgCodec = codecId
            mime = mimeFor(codecId)
            releaseCodec()
            maybeStart()
        }
    }

    private fun mimeFor(codecId: Int) = when (codecId) {
        1 -> MediaFormat.MIMETYPE_VIDEO_HEVC
        2 -> "video/av01"
        else -> MediaFormat.MIMETYPE_VIDEO_AVC
    }

    private fun maybeStart() {
        if (!started) { android.util.Log.e("PCRemote", "RR maybeStart: not started"); return }
        if (surface == null) { android.util.Log.e("PCRemote", "RR maybeStart: no surface"); return }
        android.util.Log.e("PCRemote", "RR maybeStart: building codec")
        releaseCodec()

        // The host names no geometry up front; the decoder takes it from the
        // bitstream, so start from a sane placeholder.
        val w = if (vw > 0) vw else 1280
        val h = if (vh > 0) vh else 720

        try {
            val fmt = MediaFormat.createVideoFormat(mime, w, h)
            // Only ask for surface output when the codec actually supports it.
            // Software codecs on an emulator often do not, and forcing the
            // key makes the codec refuse to start.
            val codecName = findDecoder(fmt) ?: return
            val probe = MediaCodec.createByCodecName(codecName)
            val caps = try {
                probe.codecInfo.getCapabilitiesForType(mime)
            } catch (_: Throwable) {
                null
            }
            try { probe.release() } catch (_: Throwable) {}

            val surfaceCapable = caps?.colorFormats?.contains(
                MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface) ?: true
            if (surfaceCapable) {
                fmt.setInteger(MediaFormat.KEY_COLOR_FORMAT, 0x7F000789) // COLOR_FormatSurface
            }
            if (Build.VERSION.SDK_INT >= 30) fmt.setInteger(MediaFormat.KEY_LOW_LATENCY, 1)
            applyCsd(fmt)

            val c = MediaCodec.createByCodecName(codecName)
            try {
                c.configure(fmt, surface, null, 0)
            } catch (e: MediaCodec.CodecException) {
                // Low latency is optional; drop it and try again.
                if (Build.VERSION.SDK_INT >= 30) {
                    fmt.removeKey(MediaFormat.KEY_LOW_LATENCY)
                    c.configure(fmt, surface, null, 0)
                } else {
                    throw e
                }
            }
            c.start()
            codec = c
        } catch (t: Throwable) {
            codec = null
            onError?.invoke("decoder: ${t.message}")
        }
    }

    /**
     * Pick a decoder for the format. AV1 has no guaranteed decoder, so the
     * hardware accelerated ones are searched explicitly.
     */
    private fun findDecoder(fmt: MediaFormat): String? {
        if (mime != "video/av01") {
            return MediaCodecList(1).findDecoderForFormat(fmt)
        }
        if (Build.VERSION.SDK_INT < 29) return null
        try {
            for (info in MediaCodecList(1).codecInfos) {
                if (info.isEncoder) continue
                if (!info.isHardwareAccelerated) continue
                for (t in info.supportedTypes) {
                    if (t.equals(mime, ignoreCase = true)) {
                        val caps = info.getCapabilitiesForType(mime)
                        if (caps.isFormatSupported(fmt)) return info.name
                    }
                }
            }
        } catch (_: Throwable) {
        }
        return MediaCodecList(1).findDecoderForFormat(fmt)
    }

    /**
     * MediaCodec wants codec-specific data without start codes: H.264 takes
     * SPS in csd-0 and PPS in csd-1; HEVC takes VPS+SPS+PPS concatenated in
     * csd-0.
     */
    private fun applyCsd(fmt: MediaFormat) {
        val raw = csd ?: return
        if (raw.isEmpty()) return
        val nals = splitNals(raw)
        if (nals.isEmpty()) return

        if (mime == MediaFormat.MIMETYPE_VIDEO_HEVC) {
            var total = 0
            for (n in nals) total += n.size
            val joined = ByteArray(total)
            var off = 0
            for (n in nals) {
                System.arraycopy(n, 0, joined, off, n.size)
                off += n.size
            }
            fmt.setByteBuffer("csd-0", ByteBuffer.wrap(joined))
        } else if (mime == MediaFormat.MIMETYPE_VIDEO_AVC) {
            val sps = nals.firstOrNull { it.isNotEmpty() && (it[0].toInt() and 0x1F) == 7 }
            val pps = nals.firstOrNull { it.isNotEmpty() && (it[0].toInt() and 0x1F) == 8 }
            if (sps != null) fmt.setByteBuffer("csd-0", ByteBuffer.wrap(sps))
            if (pps != null) fmt.setByteBuffer("csd-1", ByteBuffer.wrap(pps))
        }
    }

    private fun splitNals(buf: ByteArray): List<ByteArray> {
        val out = ArrayList<ByteArray>()
        var i = 0
        var start = -1
        while (i + 3 <= buf.size) {
            if (buf[i] == 0.toByte() && buf[i + 1] == 0.toByte() && buf[i + 2] == 1.toByte()) {
                if (start >= 0 && i > start) out.add(trimTrailingZeros(buf, start, i))
                i += 3
                start = i
            } else {
                i++
            }
        }
        if (start in 0 until buf.size) out.add(trimTrailingZeros(buf, start, buf.size))
        return out
    }

    private fun trimTrailingZeros(buf: ByteArray, from: Int, to: Int): ByteArray {
        var end = to
        while (end > from && buf[end - 1] == 0.toByte()) end--
        return buf.copyOfRange(from, end)
    }

    private fun releaseCodec() {
        val c = codec ?: return
        codec = null
        frameCount = 0
        try { c.stop() } catch (_: Throwable) {}
        try { c.release() } catch (_: Throwable) {}
    }

    private var frameCount = 0
    /** Feed one access unit. */
    fun onFrame(payload: ByteArray, ptsUs: Long) {
        val c = codec ?: run { android.util.Log.e("PCRemote", "RR onFrame: no codec"); return }
        frameCount++
        if (frameCount % 30 == 0) android.util.Log.e("PCRemote", "RR onFrame: $frameCount frames")
        val data = stripAv1Header(payload) ?: return
        try {
            var idx = c.dequeueInputBuffer(0)
            if (idx < 0) {
                drain(c)
                idx = c.dequeueInputBuffer(4000)
            }
            if (idx >= 0) {
                val buf = c.getInputBuffer(idx)
                if (buf == null) {
                    c.queueInputBuffer(idx, 0, 0, ptsUs, 0)
                } else {
                    buf.clear()
                    if (data.size <= buf.remaining()) {
                        buf.put(data)
                        c.queueInputBuffer(idx, 0, data.size, ptsUs, 0)
                    } else {
                        c.queueInputBuffer(idx, 0, 0, ptsUs, 0)
                    }
                }
            }
            drain(c)
        } catch (t: Throwable) {
            onError?.invoke("decode: ${t.message}")
        }
    }

    /**
     * An AV1 access unit arrives with a twelve byte header in front of the
     * data. It is only stripped when the header claims the exact size of what
     * follows and carries no flag bits that would change the meaning.
     */
    private fun stripAv1Header(payload: ByteArray): ByteArray? {
        if (cfgCodec != 2) return payload
        if (payload.size <= 12) return payload
        val len = (payload[0].toInt() and 0xFF) or
                ((payload[1].toInt() and 0xFF) shl 8) or
                ((payload[2].toInt() and 0xFF) shl 16) or
                ((payload[3].toInt() and 0xFF) shl 24)
        if (len != payload.size - 12) return payload
        if ((payload[12].toInt() and 0x81) != 0) return payload
        return payload.copyOfRange(12, payload.size)
    }

    private fun drain(c: MediaCodec) {
        val info = MediaCodec.BufferInfo()
        while (true) {
            val out = c.dequeueOutputBuffer(info, 0)
            if (out == MediaCodec.INFO_TRY_AGAIN_LATER) return
            if (out == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
                val f = c.outputFormat
                val w = f.getInteger(MediaFormat.KEY_WIDTH)
                val h = f.getInteger(MediaFormat.KEY_HEIGHT)
                if (w > 0 && h > 0) onVideoSize?.invoke(w, h)
                continue
            }
            if (out >= 0) c.releaseOutputBuffer(out, true)
            else return
        }
    }
}
