package com.pcremote.net

import android.graphics.Bitmap
import com.pcremote.protocol.LE
import com.pcremote.protocol.MsgType
import com.pcremote.render.AudioPlayer
import com.pcremote.render.RemoteRenderer
import java.io.BufferedInputStream
import java.io.BufferedOutputStream
import java.net.InetSocketAddress
import java.net.Socket
import java.util.concurrent.Executors

/**
 * The client end of the link.
 *
 * Wire format: u16 BE length | u8 type | payload. The length counts the type
 * byte plus the payload. Every field inside a payload is big endian.
 *
 * server -> client
 *   0x01 STREAM_INFO   u8 codec | u16 width | u16 height
 *   0x02 AUDIO_STATUS  u8 sub  (0x00 speaker format: u32 rate | u8 ch | u8 bits)
 *   0x04 DEVICE_STATUS u8 sub  (0x07 cursor, 0x0B monitors)
 *   0x05 VIDEO_FRAME   the access unit
 *   0x07 AUDIO_FRAME   the pcm bytes
 *   0x24 RESPONSE      u8 sub  (file and task replies)
 *
 * client -> server
 *   0x20 SESSION  the 50 byte session report
 *   0x21 INPUT    u8 kind | data
 *   0x22 CONTROL  u8 sub  | data
 *   0x23 REQUEST  u8 sub  | data
 */
class Connection(
    private val ip: String,
    private val port: Int,
    renderer: RemoteRenderer
) : Transport {
    /**
     * The renderer can be swapped: the connection survives a tab switch, but the
     * decoder must follow the SurfaceView that is actually on screen.
     */
    @Volatile var renderer: RemoteRenderer = renderer
        set(value) {
            val old = field
            if (old !== value) {
                old.stop()
                field = value
                val w = videoWidth
                val h = videoHeight
                if (w > 0 && h > 0) value.configure(w, h, codecIndex, null)
            }
        }

    /** The codec the host is sending. */
    @Volatile var codecIndex = 0
    @Volatile private var announced = false

    @Volatile private var socket: Socket? = null
    @Volatile private var out: BufferedOutputStream? = null
    @Volatile private var running = false
    private var thread: Thread? = null

    val audio = AudioPlayer()

    override var onConnected: ((Int, Int) -> Unit)? = null
    override var onDisconnected: ((String) -> Unit)? = null
    var onCursor: ((Float, Float, Int) -> Unit)? = null
    /** The host's pointer bitmap, its hotspot, and the image itself. */
    var onCursorShape: ((Bitmap, Int, Int) -> Unit)? = null
    var onDirList: ((List<Triple<Int, Long, String>>) -> Unit)? = null
    var onFileData: ((String, ByteArray) -> Unit)? = null
    var onTaskList: ((List<HostTask>) -> Unit)? = null
    var onTaskEnd: ((Int, Boolean) -> Unit)? = null
    var onAuthResult: ((Boolean) -> Unit)? = null

    override var onFrame: ((ByteArray) -> Unit)? = null

    /** One row of the host's task table. */
    data class HostTask(
        val pid: Int,
        val name: String,
        val cpuPercent: Int,
        val memoryBytes: Long,
        val path: String,
        val responsive: Boolean
    )

    @Volatile var videoWidth = 0
    @Volatile var videoHeight = 0
    @Volatile var cursorX = 0.5f
    @Volatile var cursorY = 0.5f

    override fun isConnected(): Boolean = socket != null && socket?.isConnected == true

    fun close() = stop()

    private val sendExecutor = Executors.newSingleThreadExecutor()
    private val outLock = Any()

    private val keepAlive = SessionKeepAlive(renderer.context)

    override fun start(): Boolean {
        if (running) return true
        running = true
        keepAlive.acquire()
        thread = Thread({ runLoop() }, "pc-remote-rx").also { it.isDaemon = true; it.start() }
        return true
    }

    override fun send(frame: ByteArray): Boolean {
        write(frame)
        return socket != null
    }

    override fun stop() {
        running = false
        keepAlive.release()
        try { socket?.close() } catch (_: Throwable) {}
        socket = null
        out = null
    }

    // ------------------------------------------------------------------
    // reading
    // ------------------------------------------------------------------

    private fun runLoop() {
        var reason = "closed"
        try {
            val s = Socket()
            s.tcpNoDelay = true
            s.connect(InetSocketAddress(ip, port), 5000)
            socket = s
            out = BufferedOutputStream(s.getOutputStream())
            val input = BufferedInputStream(s.getInputStream())

            sendSession()
            reason = "eof"

            while (running) {
                val head = ByteArray(4)
                if (!readFully(input, head)) break
                val length = BE.getU32(head, 0)
                if (length <= 0) continue
                val body = ByteArray(length)
                if (!readFully(input, body)) break
                handle(body[0].toInt() and 0xFF, body, 1, length - 1)
            }
        } catch (t: Throwable) {
            reason = t.message ?: t.javaClass.simpleName
        } finally {
            running = false
            try { socket?.close() } catch (_: Throwable) {}
            socket = null
            out = null
            onDisconnected?.invoke(reason)
        }
    }

    private fun readFully(input: BufferedInputStream, buf: ByteArray): Boolean {
        var got = 0
        while (got < buf.size) {
            val n = try { input.read(buf, got, buf.size - got) } catch (_: Throwable) { return false }
            if (n <= 0) return false
            got += n
        }
        return true
    }

    private fun handle(type: Int, body: ByteArray, off: Int, len: Int) {
        when (type) {
            MsgType.STREAM_INFO.code -> {
                if (len < 5) return
                codecIndex = body[off].toInt() and 0xFF
                val w = BE.getU16(body, off + 1)
                val h = BE.getU16(body, off + 3)
                videoWidth = w
                videoHeight = h
                renderer.configure(w, h, codecIndex, null)
                if (!announced) { announced = true; onConnected?.invoke(w, h) }
            }
            MsgType.VIDEO_FRAME.code -> {
                val f = body.copyOfRange(off, off + len)
                renderer.onFrame(f, 0L)
                onFrame?.invoke(f)
            }
            MsgType.DEVICE_STATUS.code -> handleDeviceStatus(body, off, len)
            MsgType.AUDIO_STATUS.code -> handleAudioStatus(body, off, len)
            MsgType.AUDIO_FRAME.code -> audio.play(body.copyOfRange(off, off + len))
            MsgType.AUTH.code -> onAuthResult?.invoke(len >= 1 && body[off].toInt() == 0)
            MsgType.AUTH.code -> onAuthResult?.invoke(len >= 1 && body[off].toInt() == 0)
            MsgType.RESPONSE.code -> handleResponse(body, off, len)
            else -> {}
        }
    }

    private fun handleDeviceStatus(body: ByteArray, off: Int, len: Int) {
        if (len < 1) return
        when (body[off].toInt() and 0xFF) {
            MsgType.DS_CURSOR_POS.code -> {
                if (len < 13) return
                val x = BE.getF32(body, off + 1)
                val y = BE.getF32(body, off + 5)
                val flags = BE.getU32(body, off + 9)
                cursorX = x
                cursorY = y
                onCursor?.invoke(x, y, flags)
            }
            MsgType.DS_CURSOR_SHAPE.code -> {
                // u16 w | u16 h | u16 hotX | u16 hotY | w*h*4 RGBA
                if (len < 9) return
                val w = BE.getU16(body, off + 1)
                val h = BE.getU16(body, off + 3)
                val hx = BE.getU16(body, off + 5)
                val hy = BE.getU16(body, off + 7)
                if (w <= 0 || h <= 0 || w > 512 || h > 512) return
                if (off + 9 + w * h * 4 > off + len) return
                val n = w * h
                val px = IntArray(n)
                var p = off + 9
                for (i in 0 until n) {
                    val r = body[p].toInt() and 0xFF
                    val g = body[p + 1].toInt() and 0xFF
                    val b = body[p + 2].toInt() and 0xFF
                    val a = body[p + 3].toInt() and 0xFF
                    px[i] = (a shl 24) or (r shl 16) or (g shl 8) or b
                    p += 4
                }
                onCursorShape?.invoke(
                    Bitmap.createBitmap(px, w, h, Bitmap.Config.ARGB_8888), hx, hy)
            }
            MsgType.DS_MONITORS.code -> {
                if (len < 5) return
                val count = BE.getU32(body, off + 1)
                var p = off + 5
                for (i in 0 until count) {
                    if (p + 24 > off + len) break
                    p += 24
                }
            }
        }
    }

    private fun handleAudioStatus(body: ByteArray, off: Int, len: Int) {
        if (len < 7) return
        if ((body[off].toInt() and 0xFF) != MsgType.AS_SPEAKER_FORMAT.code) return
        val rate = BE.getU32(body, off + 1)
        val ch = body[off + 5].toInt() and 0xFF
        val bits = body[off + 6].toInt() and 0xFF
        audio.configure(rate, ch, bits)
    }

    private fun handleResponse(body: ByteArray, off: Int, len: Int) {
        if (len < 1) return
        when (body[off].toInt() and 0xFF) {
            MsgType.RSP_DIR_LIST.code -> handleDirList(body, off + 1, len - 1)
            MsgType.RSP_FILE_DATA.code -> handleFileData(body, off + 1, len - 1)
            MsgType.RSP_TASK_DATA.code -> handleTaskList(body, off + 1, len - 1)
            MsgType.RSP_TASK_END.code -> {
                if (len < 6) return
                val pid = BE.getU32(body, off + 1)
                val ok = (body[off + 5].toInt() and 0xFF) != 0
                onTaskEnd?.invoke(pid, ok)
            }
        }
    }

    private fun handleDirList(p: ByteArray, off: Int, len: Int) {
        if (len < 4) return
        val count = BE.getU32(p, off)
        val out = mutableListOf<Triple<Int, Long, String>>()
        var o = off + 4
        for (i in 0 until count) {
            if (o + 1 + 8 + 2 > off + len) break
            val type = p[o].toInt() and 0xFF; o++
            val size = BE.getU64(p, o); o += 8
            val nlen = BE.getU16(p, o); o += 2
            if (o + nlen > off + len) break
            out.add(Triple(type, size, String(p, o, nlen, Charsets.UTF_8)))
            o += nlen
        }
        onDirList?.invoke(out)
    }

    private fun handleFileData(p: ByteArray, off: Int, len: Int) {
        if (len < 4) return
        val plen = BE.getU32(p, off)
        if (off + 4 + plen + 8 > off + len) return
        val path = String(p, off + 4, plen, Charsets.UTF_8)
        var o = off + 4 + plen
        val size = BE.getU64(p, o); o += 8
        onFileData?.invoke(path, p.copyOfRange(o, off + len))
    }

    private fun handleTaskList(p: ByteArray, off: Int, len: Int) {
        if (len < 4) return
        val count = BE.getU32(p, off)
        val out = ArrayList<HostTask>()
        var o = off + 4
        for (i in 0 until count) {
            if (o + 4 > off + len) break
            val pid = BE.getU32(p, o); o += 4
            if (o >= off + len) break
            val nlen = p[o].toInt() and 0xFF; o += 1
            if (o + nlen > off + len) break
            val name = String(p, o, nlen, Charsets.UTF_8); o += nlen
            if (o + 4 > off + len) break
            val cpu = BE.getU32(p, o); o += 4
            if (o + 8 > off + len) break
            val mem = BE.getU64(p, o); o += 8
            if (o >= off + len) break
            val plen = p[o].toInt() and 0xFF; o += 1
            if (o + plen > off + len) break
            val path = String(p, o, plen, Charsets.UTF_8); o += plen
            if (o >= off + len) break
            val responsive = (p[o].toInt() and 0xFF) != 0; o += 1
            out.add(HostTask(pid, name, cpu, mem, path, responsive))
        }
        onTaskList?.invoke(out)
    }

    // ------------------------------------------------------------------
    // sending
    // ------------------------------------------------------------------

    private val sendExecutorRef: java.util.concurrent.ExecutorService get() = sendExecutor

    private fun write(frame: ByteArray) {
        android.util.Log.e("PCRemote", "WRITE " + frame.size + " bytes connected=" + (socket != null))
        val o = out ?: run {
            android.util.Log.e("PCRemote", "WRITE dropped: no socket")
            return
        }
        sendExecutor.execute {
            synchronized(outLock) {
                try {
                    o.write(frame)
                    o.flush()
                } catch (_: Throwable) {
                }
            }
        }
    }

    private fun frame(type: Int, payload: ByteArray): ByteArray {
        // The length is 32 bit: an access unit can be larger than 64 KB.
        val len = 1 + payload.size
        val out = ByteArray(4 + len)
        BE.putU32(out, 0, len)
        out[4] = (type and 0xFF).toByte()
        payload.copyInto(out, 5)
        return out
    }

    private fun frameSub(type: Int, sub: Int, payload: ByteArray): ByteArray {
        val body = ByteArray(1 + payload.size)
        body[0] = (sub and 0xFF).toByte()
        payload.copyInto(body, 1)
        return frame(type, body)
    }

    /** The session report: what our decoder can do and what we want. */
    private fun sendSession() {
        val b = ByteArray(50)
        b[0] = 0x00
        b[1] = 0x00
        b[2] = 0x00          // screen diagonal, filled in by the UI when known
        b[3] = 0x00          // adjust screen
        BE.putU32(b, 4, videoWidth)
        BE.putU32(b, 8, videoHeight)
        b[12] = 0x00
        b[13] = 0x01         // show cursor
        b[14] = 0x00
        b[15] = 0x01
        b[16] = 0x00
        b[17] = 0x01
        b[18] = 0x00
        b[19] = 60          // fps
        b[20] = 0x02
        BE.putU32(b, 21, 0)      // decoder min width
        BE.putU32(b, 25, 0)      // decoder max width
        BE.putU32(b, 29, 0)      // decoder min height
        BE.putU32(b, 33, 0)      // decoder max height
        b[37] = 0x10              // cursor capability: v2
        b[38] = 0x00
        b[39] = 0x01
        BE.putU32(b, 40, 1920)    // requested width
        BE.putU32(b, 44, 1080)    // requested height
        b[48] = 0x00
        b[49] = 0x00
        write(frame(MsgType.SESSION.code, b))
    }

    fun sendMouseAbs(x: Float, y: Float, buttons: Int) {
        val p = ByteArray(9)
        BE.putF32(p, 0, x)
        BE.putF32(p, 4, y)
        p[8] = (buttons and 0xFF).toByte()
        write(frameSub(MsgType.INPUT.code, MsgType.IN_MOUSE_ABS.code, p))
    }

    fun sendMouseRel(dx: Int, dy: Int) {
        val p = ByteArray(8)
        BE.putU32(p, 0, dx)
        BE.putU32(p, 4, dy)
        write(frameSub(MsgType.INPUT.code, MsgType.IN_MOUSE_REL.code, p))
    }

    fun sendKey(vk: Int, down: Boolean) {
        val p = ByteArray(5)
        BE.putU32(p, 0, vk)
        p[4] = if (down) 1 else 0
        write(frameSub(MsgType.INPUT.code, MsgType.IN_KEY.code, p))
    }

    fun sendScroll(delta: Int) {
        val p = ByteArray(4)
        BE.putU32(p, 0, delta)
        write(frameSub(MsgType.INPUT.code, MsgType.IN_SCROLL.code, p))
    }

    fun sendClipboard(text: String) {
        val chars = text.toCharArray()
        val p = ByteArray(4 + chars.size * 2)
        BE.putU32(p, 0, chars.size)
        var o = 4
        for (c in chars) {
            LE.putU16(p, o, c.code)
            o += 2
        }
        write(frameSub(MsgType.INPUT.code, MsgType.IN_CLIPBOARD.code, p))
    }

    /** The 15 byte controller report. */
    fun sendGamepadReport(report: ByteArray) {
        if (report.size < 15) return
        write(frameSub(MsgType.INPUT.code, MsgType.IN_GAMEPAD.code, report.copyOfRange(0, 15)))
    }


    /**
     * Build the 15 byte controller report from the app's button mask.
     *
     * Report layout: [0] id, [1] player, [2] reserved, [3] buttons low,
     * [4] buttons high, [5] left trigger, [6] right trigger, [7..14] the two
     * sticks as little endian 16 bit values.
     *
     * Button bits: byte 3 holds A, B, X, Y, LB, RB, dpad up, dpad down;
     * byte 4 holds dpad left, dpad right, back, start.
     */
    fun sendGamepadButtons(mask: Int) {
        val r = ByteArray(15)
        r[0] = 0x30
        fun set(byteIndex: Int, bit: Int) {
            r[byteIndex] = (r[byteIndex].toInt() or (1 shl bit)).toByte()
        }
        if (mask and 1 != 0) set(3, 6)      // dpad up
        if (mask and 2 != 0) set(3, 7)      // dpad down
        if (mask and 4 != 0) set(4, 0)      // dpad left
        if (mask and 8 != 0) set(4, 1)      // dpad right
        if (mask and 16 != 0) set(3, 0)     // A
        if (mask and 32 != 0) set(3, 1)     // B
        if (mask and 64 != 0) set(3, 2)     // X
        if (mask and 128 != 0) set(3, 3)    // Y
        if (mask and 256 != 0) set(3, 4)    // LB
        if (mask and 512 != 0) set(3, 5)    // RB
        if (mask and 1024 != 0) set(4, 3)   // start
        if (mask and 2048 != 0) set(4, 2)   // select
        sendGamepadReport(r)
    }

    /** Ask the host for its process table. */
    fun sendTaskList() {
        write(frameSub(MsgType.REQUEST.code, MsgType.REQ_TASK_LIST.code, ByteArray(0)))
    }

    /** Ask the host to close a process. */
    fun sendEndTask(pid: Int) {
        val p = ByteArray(4)
        BE.putU32(p, 0, pid)
        write(frameSub(MsgType.REQUEST.code, MsgType.REQ_TASK_END.code, p))
    }

    /** Ask the host to list a directory. */
    fun sendListDir(path: String) {
        write(frameSub(MsgType.REQUEST.code, MsgType.REQ_LIST_DIR.code, path.toByteArray(Charsets.UTF_8)))
    }

    /** Ask the host to send a file. */
    fun sendGetFile(path: String) {
        write(frameSub(MsgType.REQUEST.code, MsgType.REQ_GET_FILE.code, path.toByteArray(Charsets.UTF_8)))
    }

    /** Ask the host for a fresh keyframe. */
    fun sendAuth(token: String) {
        write(frame(MsgType.AUTH.code, token.toByteArray(Charsets.UTF_8)))
    }

    fun sendKeyframeRequest() {
        write(frameSub(MsgType.CONTROL.code, MsgType.CTL_KEYFRAME_REQUEST.code, ByteArray(0)))
    }

    /** Ask the host to resend the pointer bitmap, e.g. after reopening the screen. */
    fun sendCursorShapeRequest() {
        write(frameSub(MsgType.CONTROL.code, MsgType.CTL_CURSOR_SHAPE_REQUEST.code, ByteArray(0)))
    }

    /** Ask the host to switch codec: 0 H.264, 1 HEVC, 2 AV1. */
    fun sendCodecSwitch(codec: Int) {
        val p = ByteArray(1)
        p[0] = (codec and 0xFF).toByte()
        write(frameSub(MsgType.CONTROL.code, MsgType.CTL_CODEC_SWITCH.code, p))
    }

    fun sendMonitorSwitch(index: Int) {
        val p = ByteArray(1)
        p[0] = (index and 0xFF).toByte()
        write(frameSub(MsgType.CONTROL.code, MsgType.CTL_MONITOR_SWITCH.code, p))
    }

    fun sendVolume(delta: Int) {
        val p = ByteArray(4)
        BE.putF32(p, 0, (delta.coerceIn(-100, 100) / 100f).coerceIn(0f, 1f))
        write(frameSub(MsgType.CONTROL.code, MsgType.CTL_VOLUME.code, p))
    }

    fun sendPower(action: Int) {
        val p = ByteArray(1)
        p[0] = (action and 0xFF).toByte()
        write(frameSub(MsgType.CONTROL.code, MsgType.CTL_POWER.code, p))
    }

    fun sendMediaKey(key: Int) {
        val p = ByteArray(1)
        p[0] = (key and 0xFF).toByte()
        write(frameSub(MsgType.CONTROL.code, MsgType.CTL_MEDIA_KEY.code, p))
    }
}

/** Big endian helpers, the order the link uses. */
object BE {
    fun putU16(b: ByteArray, off: Int, v: Int) {
        b[off] = ((v ushr 8) and 0xFF).toByte()
        b[off + 1] = (v and 0xFF).toByte()
    }
    fun putU32(b: ByteArray, off: Int, v: Int) {
        b[off] = ((v ushr 24) and 0xFF).toByte()
        b[off + 1] = ((v ushr 16) and 0xFF).toByte()
        b[off + 2] = ((v ushr 8) and 0xFF).toByte()
        b[off + 3] = (v and 0xFF).toByte()
    }
    fun putF32(b: ByteArray, off: Int, v: Float) = putU32(b, off, v.toRawBits())
    fun getU16(b: ByteArray, off: Int): Int =
        ((b[off].toInt() and 0xFF) shl 8) or (b[off + 1].toInt() and 0xFF)
    fun getU32(b: ByteArray, off: Int): Int =
        ((b[off].toInt() and 0xFF) shl 24) or ((b[off + 1].toInt() and 0xFF) shl 16) or
        ((b[off + 2].toInt() and 0xFF) shl 8) or (b[off + 3].toInt() and 0xFF)
    fun getF32(b: ByteArray, off: Int): Float = Float.fromBits(getU32(b, off))
    fun getU64(b: ByteArray, off: Int): Long {
        var r = 0L
        for (i in 0 until 8) r = r or ((b[off + i].toLong() and 0xFF) shl ((7 - i) * 8))
        return r
    }
}
