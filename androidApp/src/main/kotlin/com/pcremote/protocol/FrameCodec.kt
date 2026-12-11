package com.pcremote.protocol

/**
 * Host link framing.
 *
 * Wire layout of one message:
 *
 *     u16 BE length | u8 type | payload
 *
 * `length` counts the type byte plus the payload, so a frame is
 * `2 + length` bytes on the wire. The host skips the two length bytes and
 * then treats the next byte as the message type.
 *
 * All multi-byte fields inside a payload are BIG endian.
 */
object FrameCodec {

    /** Largest frame we accept, to bound memory on a malformed stream. */
    const val MAX_FRAME = 1 shl 20

    /** Build one frame: u16 length | u8 type | payload. */
    fun encode(type: Int, payload: ByteArray = ByteArray(0)): ByteArray {
        val len = 1 + payload.size
        require(len <= 0xFFFF) { "frame too large: $len" }
        val out = ByteArray(2 + len)
        out[0] = ((len ushr 8) and 0xFF).toByte()
        out[1] = (len and 0xFF).toByte()
        out[2] = (type and 0xFF).toByte()
        payload.copyInto(out, 3)
        return out
    }

    /** Build one frame whose first payload byte is a sub-code of [type]. */
    fun encodeSub(type: Int, sub: Int, payload: ByteArray = ByteArray(0)): ByteArray =
        encode(type, ByteArray(1 + payload.size).also {
            it[0] = (sub and 0xFF).toByte()
            payload.copyInto(it, 1)
        })
}

/** One decoded message. [payload] excludes the type byte. */
data class Frame(val type: Int, val payload: ByteArray) {
    override fun equals(other: Any?): Boolean =
        other is Frame && other.type == type && other.payload.contentEquals(payload)

    override fun hashCode(): Int = 31 * type + payload.contentHashCode()
}

/**
 * Incremental frame reader. Feed it whatever the socket hands you; it emits
 * whole frames as they become available.
 *
 * It also understands the host's fragmented form: a frame whose type is
 * [KIND_FRAGMENT] carries a 16-bit sequence number in the length field and a
 * 5-byte header (4 bytes + type) before the chunk, and must be reassembled
 * before use.
 */
class FrameReader {

    private var buf = ByteArray(8192)
    private var len = 0

    /** Total bytes buffered but not yet forming a complete frame. */
    val pending: Int get() = len

    fun feed(data: ByteArray, count: Int = data.size): List<Frame> {
        if (count <= 0) return emptyList()
        ensureCapacity(len + count)
        System.arraycopy(data, 0, buf, len, count)
        len += count

        val out = ArrayList<Frame>()
        var off = 0
        while (true) {
            if (len - off < 2) break
            val length = ((buf[off].toInt() and 0xFF) shl 8) or (buf[off + 1].toInt() and 0xFF)
            if (length == 0) { off += 2; continue }          // stray, skip
            val total = 2 + length
            if (total > FrameCodec.MAX_FRAME) { off += 2; continue }    // runaway, resync
            if (len - off < total) break
            val type = buf[off + 2].toInt() and 0xFF
            if (type == KIND_FRAGMENT) {
                val frag = Fragments.accept(buf, off, length)
                if (frag != null) out.add(frag)
            } else {
                out.add(Frame(type, buf.copyOfRange(off + 3, off + total)))
            }
            off += total
        }
        if (off > 0) {
            System.arraycopy(buf, off, buf, 0, len - off)
            len -= off
        }
        return out
    }

    private fun ensureCapacity(need: Int) {
        if (need <= buf.size) return
        var n = buf.size
        while (n < need) n = n shl 1
        buf = buf.copyOf(n)
    }

    companion object {
        const val KIND_FRAGMENT = 28
    }
}

/**
 * Reassembles fragmented frames.
 *
 * Fragment layout (after the two length bytes):
 *
 *     u8  type = 28
 *     u8  flags      bit7 = start, bit6 = end, low 5 bits = payload type
 *     u8  type
 *     u8  b0  b1  b2  b3     (reserved / chunk index)
 *     ... chunk bytes
 *
 * The 16-bit length field of a fragment carries the sequence number, not a
 * length.
 */
object Fragments {

    private var chunks = ArrayList<ByteArray>()
    private var expect = 0
    private var payloadType = 0

    fun reset() {
        chunks = ArrayList()
        expect = 0
        payloadType = 0
    }

    /**
     * Feed one framed fragment. Returns the assembled frame when the last
     * fragment arrives, otherwise null.
     */
    fun accept(buf: ByteArray, off: Int, length: Int): Frame? {
        if (length < 5) return null
        val flags = buf[off + 2].toInt() and 0xFF
        val type = buf[off + 3].toInt() and 0xFF
        val start = (flags and 0x80) != 0
        val end = (flags and 0x40) != 0
        val chunk = buf.copyOfRange(off + 4, off + 2 + length)

        if (start) {
            reset()
            payloadType = type
            expect = 0
        }
        chunks.add(chunk)
        expect++
        if (!end) return null

        var total = 0
        for (c in chunks) total += c.size
        val out = ByteArray(total)
        var p = 0
        for (c in chunks) { c.copyInto(out, p); p += c.size }
        val t = payloadType
        reset()
        return Frame(t, out)
    }
}
