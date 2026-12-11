package com.pcremote.net

import com.pcremote.protocol.Frame
import com.pcremote.protocol.FrameCodec
import com.pcremote.protocol.FrameReader
import com.pcremote.protocol.HostCaps
import com.pcremote.protocol.HostMsg
import com.pcremote.protocol.HostPayload
import com.pcremote.render.RemoteRenderer
import java.io.BufferedInputStream
import java.io.BufferedOutputStream
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.Socket
import java.net.SocketTimeoutException
import java.util.concurrent.Executors

/**
 * Host link client.
 *
 * Bring-up:
 *   1. probe the host on UDP 28454 with {0x12, 0x01}; a one byte reply of
 *      126 means the host is ready
 *   2. open TCP 28460 and exchange host frames
 *
 * Frame format and message numbers live in `protocol/FrameCodec.kt` and
 * `protocol/HostMsg.kt`.
 */
class HostLink(
    private val host: String,
    private val port: Int = HostMsgPort.TCP,
    private val renderer: RemoteRenderer
) {

    @Volatile private var socket: Socket? = null
    @Volatile private var out: BufferedOutputStream? = null
    @Volatile private var running = false
    @Volatile private var connected = false
    private var thread: Thread? = null

    private val sendExecutor = Executors.newSingleThreadExecutor()
    private val outLock = Any()

    /** Capabilities the host announced, once it has sent them. */
    @Volatile var hostCaps: HostCaps.Host? = null
        private set

    /** Current codec index the host is sending. */
    @Volatile var codecIndex: Int = HostMsg.CODEC_H264
        private set

    var onVideoSize: ((Int, Int) -> Unit)? = null
    var onDisconnected: ((String) -> Unit)? = null
    var onCaps: ((HostCaps.Host) -> Unit)? = null
    var onCursor: ((Float, Float, Int) -> Unit)? = null
    var onMonitors: ((List<Monitor>) -> Unit)? = null

    data class Monitor(val id: Int, val primary: Boolean, val l: Int, val t: Int, val r: Int, val b: Int)

    // ------------------------------------------------------------------
    // connection
    // ------------------------------------------------------------------

    fun start() {
        if (running) return
        running = true
        thread = Thread({ runLoop() }, "host-link-rx").also { it.isDaemon = true; it.start() }
    }

    fun stop() {
        running = false
        try { socket?.close() } catch (_: Throwable) {}
        socket = null
        out = null
    }

    fun isConnected(): Boolean = connected

    private fun runLoop() {
        var reason = "closed"
        try {
            if (!handshake()) {
                onDisconnected?.invoke("handshake failed")
                return
            }
            val s = Socket()
            s.tcpNoDelay = true
            s.connect(InetSocketAddress(host, port), 5000)
            socket = s
            val o = BufferedOutputStream(s.getOutputStream())
            out = o
            val input = BufferedInputStream(s.getInputStream())
            connected = true

            sendCaps()
            sendDeviceName()

            val reader = FrameReader()
            val buf = ByteArray(64 * 1024)
            while (running) {
                val n = try {
                    input.read(buf)
                } catch (e: SocketTimeoutException) {
                    continue
                }
                if (n <= 0) break
                for (f in reader.feed(buf, n)) handle(f)
            }
            reason = "eof"
        } catch (t: Throwable) {
            reason = t.message ?: t.javaClass.simpleName
        } finally {
            connected = false
            running = false
            try { socket?.close() } catch (_: Throwable) {}
            socket = null
            out = null
            onDisconnected?.invoke(reason)
        }
    }

    /** UDP probe on the handshake port. */
    private fun handshake(): Boolean {
        return try {
            DatagramSocket().use { ds ->
                ds.soTimeout = 1500
                val addr = InetAddress.getByName(host)
                val probe = byteArrayOf(0x12, 0x01)
                ds.send(DatagramPacket(probe, probe.size, addr, HostMsgPort.HANDSHAKE))
                val reply = ByteArray(1)
                val pkt = DatagramPacket(reply, 1)
                ds.receive(pkt)
                // 126 = ready, 127 = the host wants a second step before the
                // stream opens.
                reply[0].toInt() == 126 || reply[0].toInt() == 127
            }
        } catch (t: Throwable) {
            false
        }
    }

    private fun handle(f: Frame) {
        when (f.type) {
            HostMsg.VIDEO_FRAME -> renderer.onFrame(f.payload, 0L)
            HostMsg.SESSION_START -> {
                // [0] type, [1] sub, [2] cursor capability, [4] codec index
                if (f.payload.size >= 5) {
                    val c = f.payload[4].toInt() and 0xFF
                    codecIndex = c
                    renderer.setCodec(c)
                }
            }
            HostMsg.CAPS -> {
                val text = String(f.payload, Charsets.UTF_8)
                try {
                    val caps = HostCaps.parse(text)
                    hostCaps = caps
                    onCaps?.invoke(caps)
                } catch (t: Throwable) {
                    // a malformed capability object must not kill the session
                }
            }
            HostMsg.DEVICE_STATUS -> handleDeviceStatus(f.payload)
            HostMsg.AUDIO_STATUS -> handleAudioStatus(f.payload)
            else -> {}
        }
    }

    private fun handleDeviceStatus(p: ByteArray) {
        if (p.size < 2) return
        val sub = p[1].toInt() and 0xFF
        when (sub) {
            HostMsg.DS_CURSOR_POS -> {
                if (p.size >= 14) {
                    val x = HostPayload.getF32(p, 2)
                    val y = HostPayload.getF32(p, 6)
                    val flags = HostPayload.getU32(p, 10)
                    onCursor?.invoke(x, y, flags)
                }
            }
            HostMsg.DS_MONITORS -> {
                if (p.size >= 6) {
                    val count = HostPayload.getU32(p, 2)
                    val out = ArrayList<Monitor>()
                    var off = 6
                    for (i in 0 until count) {
                        if (off + 24 > p.size) break
                        out.add(Monitor(
                            HostPayload.getU32(p, off),
                            HostPayload.getU32(p, off + 4) != 0,
                            HostPayload.getU32(p, off + 8).toInt(),
                            HostPayload.getU32(p, off + 12).toInt(),
                            HostPayload.getU32(p, off + 16).toInt(),
                            HostPayload.getU32(p, off + 20).toInt()
                        ))
                        off += 24
                    }
                    onMonitors?.invoke(out)
                }
            }
        }
    }

    private fun handleAudioStatus(p: ByteArray) {
        // The host announces the speaker and microphone stream formats here.
        // Audio decoding is a later step; the session keeps running.
    }

    // ------------------------------------------------------------------
    // sending
    // ------------------------------------------------------------------

    fun send(frame: ByteArray) {
        val o = out ?: return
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

    fun sendFrame(type: Int, payload: ByteArray) = send(FrameCodec.encode(type, payload))

    fun sendCaps() {
        sendFrame(HostMsg.CAPS, HostCaps.clientJson().toByteArray(Charsets.UTF_8))
    }

    fun sendDeviceName() {
        val name = android.os.Build.MODEL ?: "Android"
        sendFrame(HostMsg.CTL_DEVICE, HostPayload.deviceName(name))
    }

    fun sendSessionStart(
        diagonalInches: Int,
        adjustScreen: Boolean,
        width: Int,
        height: Int,
        showCursor: Boolean,
        cursorCapability: Int,
        quality: String
    ) {
        sendFrame(HostMsg.CTL_SESSION, HostPayload.sessionStart(
            diagonalInches, adjustScreen, width, height, showCursor,
            cursorCapability = cursorCapability, quality = quality
        ))
    }

    fun sendCursor(buttonState: Int, x: Float, y: Float, toolType: Int,
                   pressure: Float, orientation: Float, axis25: Float, axis24: Float) {
        sendFrame(HostMsg.CTL_CURSOR,
            HostPayload.cursor(buttonState, x, y, toolType, pressure, orientation, axis25, axis24))
    }

    fun sendTouchpad(pointers: List<HostPayload.Pointer>) {
        sendFrame(HostMsg.CTL_TOUCHPAD, HostPayload.touchpad(pointers))
    }

    fun sendVolume(level: Float) {
        sendFrame(HostMsg.CTL_AUDIO, HostPayload.volume(level))
    }

    fun sendClipboard(text: String) {
        sendFrame(HostMsg.CTL_CLIPBOARD, HostPayload.clipboardPaste(text))
    }

    fun sendKeyframeRequest() {
        sendFrame(HostMsg.CTL_SESSION, HostPayload.keyframeRequest())
    }

    fun sendMonitorSwitch(index: Int) {
        sendFrame(HostMsg.CTL_SESSION, HostPayload.monitorSwitch(index))
    }

    /** The 15 byte controller report, wrapped the way the host wants it. */
    fun sendGamepad(report: ByteArray) {
        val out = ByteArray(2 + report.size)
        out[0] = 0x00
        out[1] = 0x03
        report.copyInto(out, 2)
        send(out)
    }
}

/** The ports the host link uses. */
object HostMsgPort {
    const val LINK_UDP = 28451
    const val HANDSHAKE = 28454
    const val TCP = 28460
}

/**
 * Network discovery.
 *
 * A client sweeps its own subnet: it sends the announce packet to every
 * interface broadcast address and then to every address in the subnet, and
 * collects the identity replies.
 */
object HostDiscovery {

    private val ANNOUNCE = byteArrayOf(0x10, 0x04, 0, 0, 0, 0, 0, 0, 0, 0)

    data class Found(val address: String, val name: String, val hardwareId: String)

    /**
     * Sweep the local subnet. [onFound] is called for every host that answers.
     * Returns when [timeoutMs] is up.
     */
    fun sweep(port: Int = HostMsgPort.LINK_UDP, timeoutMs: Int = 3000, onFound: (Found) -> Unit) {
        val socket = DatagramSocket()
        socket.broadcast = true
        socket.soTimeout = 200
        val deadline = System.currentTimeMillis() + timeoutMs

        try {
            val targets = ArrayList<InetAddress>()
            for (ni in java.net.NetworkInterface.getNetworkInterfaces()) {
                for (ia in ni.interfaceAddresses) {
                    val b = ia.broadcast ?: continue
                    targets.add(b)
                    // Unicast sweep of the subnet.
                    val addr = ia.address
                    if (addr is java.net.Inet4Address) {
                        val bytes = addr.address
                        val prefix = ia.networkPrefixLength
                        val hostBits = 32 - prefix
                        val base = bytes.copyOf()
                        for (i in 0 until hostBits) base[3 - (i / 8)] =
                            (base[3 - (i / 8)].toInt() and (0xFF shl (i % 8) xor 0xFF)).toByte()
                        for (h in 1 until (1 shl hostBits)) {
                            val probe = base.copyOf()
                            for (i in 0 until hostBits) {
                                val bit = (h shr i) and 1
                                val idx = 3 - (i / 8)
                                probe[idx] = (probe[idx].toInt() or (bit shl (i % 8))).toByte()
                            }
                            try { targets.add(java.net.InetAddress.getByAddress(probe)) } catch (_: Throwable) {}
                            if (hostBits > 8) break   // keep the sweep bounded
                        }
                    }
                }
            }

            for (t in targets) {
                try {
                    socket.send(DatagramPacket(ANNOUNCE, ANNOUNCE.size, t, port))
                } catch (_: Throwable) {}
            }

            val buf = ByteArray(2048)
            while (System.currentTimeMillis() < deadline) {
                val pkt = DatagramPacket(buf, buf.size)
                try {
                    socket.receive(pkt)
                } catch (_: SocketTimeoutException) {
                    continue
                } catch (_: Throwable) {
                    break
                }
                val p = pkt.data.copyOfRange(0, pkt.length)
                if (p.size > 12 && p[0] == 0x12.toByte() && p[1] == 0x04.toByte()) {
                    val id = StringBuilder()
                    for (i in 2 until 10) id.append("%02x".format(p[i]))
                    onFound(Found(pkt.address.hostAddress ?: "", "PC", id.toString()))
                }
            }
        } finally {
            socket.close()
        }
    }
}
