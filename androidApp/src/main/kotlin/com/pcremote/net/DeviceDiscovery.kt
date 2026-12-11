package com.pcremote.net

import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetSocketAddress
import java.util.concurrent.atomic.AtomicBoolean

class DeviceDiscovery {
    data class Device(val ip: String, val port: Int, val name: String)

    /**
     * Listen once for the PC's UDP beacon.
     *
     * The socket binds to the well-known discovery port, so a previous instance
     * (or another app) may already hold it. Reuse flags let several listeners
     * coexist; a bind failure is reported as "no device" instead of crashing.
     */
    fun listenOnce(timeoutMs: Int = 3000): Device? {
        var sock: DatagramSocket? = null
        return try {
            sock = openSocket()
            sock.soTimeout = timeoutMs
            readDevice(sock)
        } catch (_: Exception) {
            null
        } finally {
            closeQuietly(sock)
        }
    }

    /**
     * Keep listening in the background so the app always knows whether a PC is
     * reachable. [onDevice] fires for every beacon received.
     */
    fun listenForever(onDevice: (Device) -> Unit, stop: AtomicBoolean): Thread {
        val t = Thread {
            var sock: DatagramSocket? = null
            try {
                sock = openSocket()
                sock.soTimeout = 1000
                while (!stop.get()) {
                    val dev = try {
                        readDevice(sock)
                    } catch (_: Exception) {
                        null
                    }
                    if (dev != null) onDevice(dev)
                }
            } catch (_: Exception) {
                // Discovery is best-effort; the manual connect dialog still works.
            } finally {
                closeQuietly(sock)
            }
        }
        t.isDaemon = true
        t.name = "pc-remote-discovery"
        t.start()
        return t
    }

    private fun openSocket(): DatagramSocket {
        val s = DatagramSocket(null)
        s.reuseAddress = true
        try { s.broadcast = true } catch (_: Exception) { }
        s.bind(InetSocketAddress(8889))
        return s
    }

    private fun readDevice(sock: DatagramSocket): Device? {
        val buf = ByteArray(256)
        val pkt = DatagramPacket(buf, buf.size)
        sock.receive(pkt)
        val msg = String(pkt.data, 0, pkt.length)
        val parts = msg.split(" ")
        if (parts.size >= 3 && parts[0] == "PCREMOTE") {
            return Device(
                pkt.address.hostAddress ?: "",
                parts[1].toIntOrNull() ?: 8888,
                parts.drop(2).joinToString(" ")
            )
        }
        return null
    }

    private fun closeQuietly(sock: DatagramSocket?) {
        try { sock?.close() } catch (_: Exception) { }
    }
}
