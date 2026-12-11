package com.pcremote.net

import android.content.Context
import android.net.wifi.WifiManager
import android.os.PowerManager
import android.util.Log

/**
 * Keeps the Wi-Fi radio and the CPU awake for the duration of a session.
 *
 * Without these, Android will put the Wi-Fi radio to sleep when the screen
 * turns off, which kills the stream even though the app is still connected.
 * The reference app takes a WifiLock named "monect:session" with
 * setReferenceCounted(false); we do the same.
 */
class SessionKeepAlive(private val context: Context) {

    private val wifiLock: WifiManager.WifiLock? by lazy {
        val wifi = context.applicationContext.getSystemService(Context.WIFI_SERVICE) as? WifiManager
        wifi?.createWifiLock(WifiManager.WIFI_MODE_FULL_HIGH_PERF, "pcremote:session")?.apply {
            setReferenceCounted(false)
        }
    }

    private val wakeLock: PowerManager.WakeLock? by lazy {
        val pm = context.applicationContext.getSystemService(Context.POWER_SERVICE) as? PowerManager
        pm?.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "pcremote:session")?.apply {
            setReferenceCounted(false)
        }
    }

    fun acquire() {
        try {
            wifiLock?.let { if (!it.isHeld) it.acquire() }
        } catch (t: Throwable) {
            Log.w("PCRemote", "wifi lock acquire failed: ${t.message}")
        }
        try {
            wakeLock?.let { if (!it.isHeld) it.acquire() }
        } catch (t: Throwable) {
            Log.w("PCRemote", "wake lock acquire failed: ${t.message}")
        }
    }

    fun release() {
        try {
            wifiLock?.let { if (it.isHeld) it.release() }
        } catch (_: Throwable) {}
        try {
            wakeLock?.let { if (it.isHeld) it.release() }
        } catch (_: Throwable) {}
    }
}
