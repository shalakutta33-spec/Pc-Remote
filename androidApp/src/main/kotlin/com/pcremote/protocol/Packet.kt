package com.pcremote.protocol

/** Monect-style capability bitmask (see defpackage/ce5.java). */
object Caps {
    const val VIDEO_H264 = 1
    const val VIDEO_HEVC = 2
    const val VIDEO_AV1 = 4
    const val CURSOR = 8
    const val MONITORS_INFO = 32
    const val MONITOR_SWITCH = 64
    const val AUDIO_PCM = 128
    const val AUDIO_ADPCM = 256
    const val AUDIO_OPUS = 512
}

enum class MsgType(val code: Int) {
    // server -> client
    STREAM_INFO(0x01),
    AUDIO_STATUS(0x02),
    DEVICE_STATUS(0x04),
    VIDEO_FRAME(0x05),
    AUDIO_FRAME(0x07),
    CAPS(0x0A),
    AUTH(0x25),

    // client -> server
    SESSION(0x20),
    INPUT(0x21),
    CONTROL(0x22),
    REQUEST(0x23),

    // server -> client replies
    RESPONSE(0x24),

    // device status sub codes
    DS_CURSOR_POS(0x07),
    DS_MONITORS(0x0B),
    DS_CURSOR_SHAPE(0x0C),

    // audio status sub codes
    AS_SPEAKER_FORMAT(0x00),

    // input kinds
    IN_TOUCHPAD(1),
    IN_CURSOR(2),
    IN_KEY(3),
    IN_MOUSE_ABS(4),
    IN_MOUSE_REL(5),
    IN_SCROLL(6),
    IN_CLIPBOARD(7),
    IN_GAMEPAD(8),

    // control sub codes
    CTL_KEYFRAME_REQUEST(1),
    CTL_CODEC_SWITCH(2),
    CTL_MONITOR_SWITCH(3),
    CTL_VOLUME(4),
    CTL_MEDIA_KEY(5),
    CTL_POWER(6),
    CTL_CURSOR_SHAPE_REQUEST(7),

    // request sub codes
    REQ_LIST_DIR(1),
    REQ_GET_FILE(2),
    REQ_PUT_FILE(3),
    REQ_TASK_LIST(4),
    REQ_TASK_END(5),

    // response sub codes
    RSP_DIR_LIST(1),
    RSP_FILE_DATA(2),
    RSP_PUT_ACK(3),
    RSP_TASK_DATA(4),
    RSP_TASK_END(5);

    companion object {
        fun fromCode(c: Int): MsgType? = entries.firstOrNull { it.code == c }
    }
}

/** A length-prefixed packet: u32 length | u8 type | payload. */
data class Packet(val type: MsgType, val payload: ByteArray) {
    val totalSize: Int get() = 4 + 1 + payload.size

    /** Returns the full on-wire bytes: u32 length | u8 type | payload. */
    fun encode(): ByteArray {
        val buf = ByteArray(4 + 1 + payload.size)
        var i = 0
        val len = 1 + payload.size
        buf[i++] = ((len ushr 24) and 0xFF).toByte()
        buf[i++] = ((len ushr 16) and 0xFF).toByte()
        buf[i++] = ((len ushr 8) and 0xFF).toByte()
        buf[i++] = (len and 0xFF).toByte()
        buf[i++] = type.code.toByte()
        payload.copyInto(buf, i)
        return buf
    }

    companion object {
        /** Decode one packet from a fully-read byte array (length already consumed). */
        fun decode(body: ByteArray): Packet? {
            if (body.isEmpty()) return null
            val type = MsgType.fromCode(body[0].toInt() and 0xFF) ?: return null
            return Packet(type, body.copyOfRange(1, body.size))
        }

        /** Read exactly `n` bytes from `read`, or null on EOF. Platform supplies `read`. */
        fun readPacket(read: (Int) -> ByteArray?): Packet? {
            val lenBytes = read(4) ?: return null
            if (lenBytes.size < 4) return null
            val len = readU32(lenBytes, 0)
            if (len < 1) return null
            val body = read(len) ?: return null
            if (body.size < len) return null
            return decode(body)
        }

        fun readU32(b: ByteArray, off: Int): Int =
            ((b[off].toInt() and 0xFF) shl 24) or
            ((b[off + 1].toInt() and 0xFF) shl 16) or
            ((b[off + 2].toInt() and 0xFF) shl 8) or
            (b[off + 3].toInt() and 0xFF)
    }
}

/** Little-endian helpers for the binary payloads (Monect uses LE on the wire for sizes). */
object LE {
    fun putU16(b: ByteArray, off: Int, v: Int) {
        b[off] = (v and 0xFF).toByte()
        b[off + 1] = ((v ushr 8) and 0xFF).toByte()
    }
    fun putU32(b: ByteArray, off: Int, v: Int) {
        b[off] = (v and 0xFF).toByte()
        b[off + 1] = ((v ushr 8) and 0xFF).toByte()
        b[off + 2] = ((v ushr 16) and 0xFF).toByte()
        b[off + 3] = ((v ushr 24) and 0xFF).toByte()
    }
    fun putF32(b: ByteArray, off: Int, v: Float) = putU32(b, off, v.toRawBits())
    fun getU16(b: ByteArray, off: Int): Int = (b[off].toInt() and 0xFF) or ((b[off + 1].toInt() and 0xFF) shl 8)
    fun getU32(b: ByteArray, off: Int): Int =
        (b[off].toInt() and 0xFF) or ((b[off + 1].toInt() and 0xFF) shl 8) or
        ((b[off + 2].toInt() and 0xFF) shl 16) or ((b[off + 3].toInt() and 0xFF) shl 24)
    fun getF32(b: ByteArray, off: Int): Float = Float.fromBits(getU32(b, off))
    fun putU64(b: ByteArray, off: Int, v: Long) {
        for (i in 0 until 8) b[off + i] = ((v ushr (i * 8)) and 0xFF).toByte()
    }
    fun getU64(b: ByteArray, off: Int): Long {
        var r = 0L
        for (i in 0 until 8) r = r or ((b[off + i].toLong() and 0xFF) shl (i * 8))
        return r
    }
}

data class VideoFrame(val seq: Int, val ptsUs: Long, val nal: ByteArray)
data class CursorPos(val x: Float, val y: Float, val flags: Int)
data class MouseAbs(val x: Float, val y: Float, val buttons: Int)
data class KeyEvent(val vk: Int, val down: Boolean)