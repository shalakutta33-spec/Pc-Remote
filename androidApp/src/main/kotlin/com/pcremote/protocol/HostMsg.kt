package com.pcremote.protocol

/**
 * Message numbers used on the host link.
 *
 * The host link is not symmetric: the same number means different things
 * depending on which way it travels, so inbound and outbound are listed
 * separately below.
 */
object HostMsg {

    // ---- host -> client -------------------------------------------------

    const val SESSION_START = 0x01
    const val AUDIO_STATUS = 0x02
    const val DEVICE_STATUS = 0x04
    const val VIDEO_FRAME = 0x05
    const val AUDIO_FRAME = 0x07
    const val AUTH = 0x09
    const val CURSOR = 0x0B
    const val AUDIO_FRAME_OPUS = 0x0C
    const val AUDIO_FRAME_OPUS2 = 0x0E
    const val AUDIO_FRAME_ADPCM = 0x0F
    const val CAPS = 0x14

    // ---- client -> host -------------------------------------------------

    const val CTL_SESSION = 0x01          // sub-codes below
    const val CTL_AUDIO = 0x02            // sub-codes below
    const val CTL_DEVICE = 0x04           // sub-codes below
    const val CTL_CLIPBOARD = 0x06        // sub-codes below
    const val CTL_TOUCHPAD = 0x07         // also file listing (sub 1)
    const val CTL_FILE_OPEN = 0x08        // sub 0
    const val CTL_CURSOR = 0x0B
    const val CTL_LAYOUT = 0x31

    // sub-codes for CTL_SESSION
    const val SUB_MONITOR_SWITCH = 0x05
    const val SUB_KEYFRAME_REQUEST = 0x06

    // sub-codes for CTL_AUDIO
    const val SUB_MIC_STARTED = 0x02
    const val SUB_VOLUME = 0x04
    const val SUB_MIC_FORMAT = 0x07
    const val SUB_SPEAKER = 0x09

    // sub-codes for CTL_DEVICE
    const val SUB_DEVICE_NAME = 0x02

    // sub-codes for CTL_CLIPBOARD
    const val SUB_CLIPBOARD_PASTE = 0x03
    const val SUB_PROJECTOR = 0x08

    // sub-codes for CTL_TOUCHPAD
    const val SUB_DIR_LIST = 0x01

    // ---- DEVICE_STATUS sub-codes (host -> client) ------------------------

    const val DS_VIBRATION = 0x01
    const val DS_MONITORS_INFO = 0x05
    const val DS_CURSOR = 0x06
    const val DS_CURSOR_POS = 0x07
    const val DS_CODEC_CHANGED = 0x08
    const val DS_MONITORS = 0x0B
    const val DS_CURSOR_SHAPE = 0x0C

    // ---- codec indexes ---------------------------------------------------

    const val CODEC_H264 = 0
    const val CODEC_HEVC = 1
    const val CODEC_AV1 = 2

    fun mimeFor(index: Int): String = when (index) {
        CODEC_HEVC -> "video/hevc"
        CODEC_AV1 -> "video/av01"
        else -> "video/avc"
    }

    /** Geometry the host should target for a given quality label. */
    fun resolutionFor(quality: String): Pair<Int, Int> = when (quality) {
        "720p" -> 1280 to 720
        "1440p" -> 2560 to 1440
        "2160p" -> 3840 to 2160
        else -> 1920 to 1080
    }
}

/**
 * Builders for the host-link payloads the client sends.
 */
object HostPayload {

    /** Big-endian helpers, matching the host's wire order. */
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

    fun getU32(b: ByteArray, off: Int): Int =
        ((b[off].toInt() and 0xFF) shl 24) or ((b[off + 1].toInt() and 0xFF) shl 16) or
        ((b[off + 2].toInt() and 0xFF) shl 8) or (b[off + 3].toInt() and 0xFF)

    fun getF32(b: ByteArray, off: Int): Float = Float.fromBits(getU32(b, off))

    /** UTF-16LE with a byte-order mark, the way the host expects strings. */
    fun utf16leBom(s: String): ByteArray {
        val raw = s.toByteArray(Charsets.UTF_16LE)
        if (raw.size >= 2 && raw[0] == 0xFF.toByte() && raw[1] == 0xFE.toByte()) return raw
        val out = ByteArray(raw.size + 2)
        out[0] = 0xFF.toByte()
        out[1] = 0xFE.toByte()
        raw.copyInto(out, 2)
        return out
    }

    /**
     * The 50-byte session-start report. The host reads the decoder limits and
     * the requested geometry out of it to pick a stream configuration.
     */
    fun sessionStart(
        diagonalInches: Int,
        adjustScreen: Boolean,
        width: Int,
        height: Int,
        showCursor: Boolean,
        fps: Int = 60,
        decoderMinWidth: Int = 0,
        decoderMaxWidth: Int = 0,
        decoderMinHeight: Int = 0,
        decoderMaxHeight: Int = 0,
        cursorCapability: Int = 0,
        quality: String = "1080p",
        adjustScreenFlag: Boolean = false
    ): ByteArray {
        val b = ByteArray(50)
        b[0] = 0x01
        b[1] = 0x00
        b[2] = (diagonalInches and 0xFF).toByte()
        b[3] = (if (adjustScreen) 1 else 0).toByte()
        putU32(b, 4, width)
        putU32(b, 8, height)
        b[12] = 0x00
        b[13] = (if (showCursor) 1 else 0).toByte()
        b[14] = 0x00
        b[15] = 0x01
        b[16] = 0x00
        b[17] = 0x01
        b[18] = 0x00
        b[19] = (fps and 0xFF).toByte()
        b[20] = 0x02
        putU32(b, 21, decoderMinWidth)
        putU32(b, 25, decoderMaxWidth)
        putU32(b, 29, decoderMinHeight)
        putU32(b, 33, decoderMaxHeight)
        b[37] = (cursorCapability and 0xFF).toByte()
        b[38] = 0x00
        b[39] = 0x01
        val (rw, rh) = HostMsg.resolutionFor(quality)
        putU32(b, 40, rw)
        putU32(b, 44, rh)
        b[48] = 0x00
        b[49] = (if (adjustScreenFlag) 1 else 0).toByte()
        return b
    }

    /** 38-byte cursor report. */
    fun cursor(
        buttonState: Int,
        x: Float,
        y: Float,
        toolType: Int,
        pressure: Float,
        orientation: Float,
        axis25: Float,
        axis24: Float
    ): ByteArray {
        val b = ByteArray(38)
        b[0] = 0x00
        b[1] = HostMsg.CURSOR.toByte()
        putU32(b, 2, buttonState)
        putF32(b, 6, x)
        putF32(b, 10, y)
        putU32(b, 14, toolType)
        putU32(b, 18, 15)
        putF32(b, 22, pressure)
        putF32(b, 26, orientation)
        putF32(b, 30, axis25)
        putF32(b, 34, axis24)
        return b
    }

    /** Touchpad report: type, pointer count, then 16 bytes per pointer. */
    fun touchpad(pointers: List<Pointer>): ByteArray {
        val b = ByteArray(2 + pointers.size * 16)
        b[0] = HostMsg.CTL_TOUCHPAD.toByte()
        b[1] = (pointers.size and 0xFF).toByte()
        var off = 2
        for (p in pointers) {
            putU32(b, off, p.id)
            putU32(b, off + 4, p.action)
            putF32(b, off + 8, p.x)
            putF32(b, off + 12, p.y)
            off += 16
        }
        return b
    }

    data class Pointer(val id: Int, val action: Int, val x: Float, val y: Float)

    // touch actions
    const val ACT_DOWN = 0x00010006
    const val ACT_MOVE = 0x00020006
    const val ACT_UP = 0x00040000

    /** Volume level 0..1. */
    fun volume(level: Float): ByteArray {
        val b = ByteArray(6)
        b[0] = HostMsg.CTL_AUDIO.toByte()
        b[1] = HostMsg.SUB_VOLUME.toByte()
        putF32(b, 2, level)
        return b
    }

    /** Clipboard paste: the text then a two-byte terminator. */
    fun clipboardPaste(text: String): ByteArray {
        val s = utf16leBom(text)
        val b = ByteArray(2 + s.size + 2)
        b[0] = HostMsg.CTL_CLIPBOARD.toByte()
        b[1] = HostMsg.SUB_CLIPBOARD_PASTE.toByte()
        s.copyInto(b, 2)
        return b
    }

    /** Device name, UTF-16LE with a byte-order mark, behind four zero bytes. */
    fun deviceName(name: String): ByteArray {
        val s = utf16leBom(name)
        val b = ByteArray(2 + 4 + s.size)
        b[0] = HostMsg.CTL_DEVICE.toByte()
        b[1] = HostMsg.SUB_DEVICE_NAME.toByte()
        s.copyInto(b, 6)
        return b
    }

    /** Directory listing request: path then name, both UTF-8. */
    fun dirList(path: String, name: String): ByteArray {
        val p = path.toByteArray(Charsets.UTF_8)
        val n = name.toByteArray(Charsets.UTF_8)
        val b = ByteArray(2 + p.size + n.size)
        b[0] = HostMsg.CTL_TOUCHPAD.toByte()
        b[1] = HostMsg.SUB_DIR_LIST.toByte()
        p.copyInto(b, 2)
        n.copyInto(b, 2 + p.size)
        return b
    }

    /** Open a file on the host: the literal "open", then path, then name. */
    fun fileOpen(path: String, name: String): ByteArray {
        val op = "open".toByteArray(Charsets.UTF_8)
        val p = path.toByteArray(Charsets.UTF_8)
        val n = name.toByteArray(Charsets.UTF_8)
        val b = ByteArray(2 + op.size + p.size + n.size)
        b[0] = HostMsg.CTL_FILE_OPEN.toByte()
        b[1] = 0x00
        op.copyInto(b, 2)
        p.copyInto(b, 2 + op.size)
        n.copyInto(b, 2 + op.size + p.size)
        return b
    }

    /** Monitor switch: the index as one byte. */
    fun monitorSwitch(index: Int): ByteArray {
        val b = ByteArray(3)
        b[0] = HostMsg.CTL_SESSION.toByte()
        b[1] = HostMsg.SUB_MONITOR_SWITCH.toByte()
        b[2] = (index and 0xFF).toByte()
        return b
    }

    /** Ask the host for a fresh keyframe. */
    fun keyframeRequest(): ByteArray = byteArrayOf(
        HostMsg.CTL_SESSION.toByte(), HostMsg.SUB_KEYFRAME_REQUEST.toByte()
    )
}

/**
 * The 15-byte controller report the host expects.
 *
 * Button index 0..7 land in the low byte, 8..15 in the high byte. The two
 * triggers are plain bytes, the two sticks are little-endian 16-bit values.
 */
class GamepadReport(playerIndex: Int) {

    private val buf = ByteArray(15)

    init {
        buf[0] = 0x30
        buf[1] = (playerIndex - 1).coerceIn(0, 3).toByte()
        buf[2] = 0x00
    }

    fun button(index: Int, down: Boolean): GamepadReport {
        if (index < 0 || index > 15) return this
        val byteIndex = if (index >= 8) 4 else 3
        val bit = index and 7
        if (down) buf[byteIndex] = (buf[byteIndex].toInt() or (1 shl bit)).toByte()
        else buf[byteIndex] = (buf[byteIndex].toInt() and (1 shl bit).inv()).toByte()
        return this
    }

    fun leftTrigger(v: Int): GamepadReport { buf[5] = v.coerceIn(0, 255).toByte(); return this }
    fun rightTrigger(v: Int): GamepadReport { buf[6] = v.coerceIn(0, 255).toByte(); return this }

    fun leftStick(x: Int, y: Int): GamepadReport {
        putLE16(buf, 7, x); putLE16(buf, 9, y); return this
    }

    fun rightStick(x: Int, y: Int): GamepadReport {
        putLE16(buf, 11, x); putLE16(buf, 13, y); return this
    }

    /** The report as the host wants it on the wire. */
    fun bytes(): ByteArray = buf.copyOf()

    private fun putLE16(b: ByteArray, off: Int, v: Int) {
        b[off] = (v and 0xFF).toByte()
        b[off + 1] = ((v shr 8) and 0xFF).toByte()
    }
}
