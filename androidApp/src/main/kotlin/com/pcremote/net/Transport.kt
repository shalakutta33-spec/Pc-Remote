package com.pcremote.net

/**
 * The thing that moves bytes between us and the host.
 *
 * Everything above this layer (the frame codec, the session report, the input
 * kinds, the capability object, the gamepad report) is carrier-agnostic and
 * talks only to a Transport. The TCP implementation is below; a WebRTC
 * implementation can be dropped in later without touching any of it.
 */
interface Transport {

    /** Start the link. Returns false on a hard failure. */
    fun start(): Boolean

    /** Stop the link and release its resources. */
    fun stop()

    /** True while a session is alive. */
    fun isConnected(): Boolean

    /** Send one frame. Returns false if the link is down. */
    fun send(frame: ByteArray): Boolean

    /** Called with each frame the host sends us. */
    var onFrame: ((ByteArray) -> Unit)?

    /** Called with the host's view size once the stream opens. */
    var onConnected: ((Int, Int) -> Unit)?

    /** Called when the link goes down. */
    var onDisconnected: ((String) -> Unit)?
}
