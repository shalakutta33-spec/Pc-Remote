package com.pcremote.protocol

import org.json.JSONObject

/**
 * Capability flags exchanged with the host.
 *
 * The host sends its capabilities as a JSON object on a capability message;
 * every group is optional and a missing group means "not supported".
 */
object HostCaps {

    // touchpad
    const val TOUCH_RELATIVE = 1
    const val TOUCH_ABSOLUTE_V1 = 2
    const val TOUCH_ABSOLUTE_V2 = 4
    const val TOUCH_WHEEL = 8
    const val TOUCH_THREE_BUTTONS = 16

    // keyboard
    const val KEY_HID_BOOT = 1
    const val KEY_SCAN_CODES = 2

    // remote desktop
    const val RD_H264 = 1
    const val RD_HEVC = 2
    const val RD_AV1 = 4
    const val RD_CURSOR_V1 = 8
    const val RD_CURSOR_V2 = 16
    const val RD_MONITORS_INFO = 32
    const val RD_MONITOR_SWITCH = 64
    const val RD_AUDIO_PCM = 128
    const val RD_AUDIO_ADPCM = 256
    const val RD_AUDIO_OPUS = 512

    // gamepad
    const val PAD_MANAGEMENT = 1
    const val PAD_X360 = 2
    const val PAD_DINPUT = 4
    const val PAD_DSU = 8
    const val PAD_FORCE_FEEDBACK = 16

    // projector
    const val PROJ_SCREEN = 1
    const val PROJ_AUDIO = 2
    const val PROJ_MEDIA_FILES = 4

    // game centre
    const val GC_LIST_GAMES = 1
    const val GC_LAUNCH_GAME = 2

    // webrtc transport
    const val RTC_ICE_RESTART = 1
    const val RTC_INPUT_CHANNEL = 2

    /** The host's capabilities, once parsed. */
    data class Host(
        val touchpad: Int = 0,
        val keyboard: Int = 0,
        val remoteDesktop: Int = 0,
        val gamepad: Int = 0,
        val projector: Int = 0,
        val gameCenter: Int = 0,
        val webrtc: Int = 0,
        val clipboardPaste: Boolean = false,
        val consumerControl: Boolean = false,
        val fileExplorer: Boolean = false,
        val uvcForward: Boolean = false,
        val microphone: Boolean = false,
        val aiAgent: Boolean = false,
        val taskManager: Boolean = false,
        val blackboard: Boolean = false,
        val platformWindows: Boolean = false,
        val platformMacos: Boolean = false
    ) {
        val platformKnown: Boolean get() = platformWindows || platformMacos

        fun has(remoteDesktopBit: Int): Boolean = (remoteDesktop and remoteDesktopBit) != 0
        fun hasTouchpad(bit: Int): Boolean = (touchpad and bit) != 0
        fun hasGamepad(bit: Int): Boolean = (gamepad and bit) != 0
        fun hasProjector(bit: Int): Boolean = (projector and bit) != 0
        fun hasWebrtc(bit: Int): Boolean = (webrtc and bit) != 0
    }

    /** Parse the capability JSON the host sends. */
    fun parse(json: String): Host {
        val o = JSONObject(json)
        return Host(
            touchpad = bits(o.optJSONObject("touchpad"), "relativeMove", TOUCH_RELATIVE,
                "absolutePositionV1", TOUCH_ABSOLUTE_V1,
                "absolutePositionV2", TOUCH_ABSOLUTE_V2,
                "wheel", TOUCH_WHEEL,
                "threeButtons", TOUCH_THREE_BUTTONS),
            keyboard = bits(o.optJSONObject("keyboard"), "hidBootReport", KEY_HID_BOOT,
                "scanCodes", KEY_SCAN_CODES),
            remoteDesktop = bits(o.optJSONObject("remoteDesktop"), "videoH264", RD_H264,
                "videoHevc", RD_HEVC,
                "videoAv1", RD_AV1,
                "cursorV1", RD_CURSOR_V1,
                "cursorV2", RD_CURSOR_V2,
                "monitorsInfo", RD_MONITORS_INFO,
                "monitorSwitch", RD_MONITOR_SWITCH,
                "audioPcm", RD_AUDIO_PCM,
                "audioAdpcm", RD_AUDIO_ADPCM,
                "audioOpus", RD_AUDIO_OPUS),
            gamepad = bits(o.optJSONObject("gamepad"), "management", PAD_MANAGEMENT,
                "x360Input", PAD_X360,
                "dinputInput", PAD_DINPUT,
                "dsuInput", PAD_DSU,
                "forceFeedback", PAD_FORCE_FEEDBACK),
            projector = bits(o.optJSONObject("projector"), "screen", PROJ_SCREEN,
                "audio", PROJ_AUDIO,
                "mediaFiles", PROJ_MEDIA_FILES),
            gameCenter = bits(o.optJSONObject("gameCenter"), "listGames", GC_LIST_GAMES,
                "launchGame", GC_LAUNCH_GAME),
            webrtc = bits(o.optJSONObject("webrtc"), "iceRestart", RTC_ICE_RESTART,
                "inputChannel", RTC_INPUT_CHANNEL),
            clipboardPaste = o.optJSONObject("clipboard")?.optBoolean("pasteText") ?: false,
            consumerControl = o.optJSONObject("mediaKeys")?.optBoolean("consumerControl") ?: false,
            fileExplorer = o.optJSONObject("fileExplorer")?.optBoolean("browse") ?: false,
            uvcForward = o.optJSONObject("camera")?.optBoolean("uvcForward") ?: false,
            microphone = o.optJSONObject("microphone")?.optBoolean("streamToHost") ?: false,
            aiAgent = o.optJSONObject("aiAgent")?.optBoolean("chat") ?: false,
            taskManager = o.optJSONObject("taskManager")?.optBoolean("webRtc") ?: false,
            blackboard = o.optJSONObject("blackboard")?.optBoolean("webRtc") ?: false,
            platformWindows = o.optJSONObject("platform")?.optBoolean("windows") ?: false,
            platformMacos = o.optJSONObject("platform")?.optBoolean("macos") ?: false
        )
    }

    private fun bits(obj: JSONObject?, vararg pairs: Any): Int {
        if (obj == null) return 0
        var m = 0
        var i = 0
        while (i + 1 < pairs.size) {
            val name = pairs[i] as String
            val bit = pairs[i + 1] as Int
            if (obj.optBoolean(name)) m = m or bit
            i += 2
        }
        return m
    }

    /**
     * The capabilities this client offers, in the same shape the host uses.
     * Sent as a capability message right after the link opens.
     */
    fun clientJson(
        remoteDesktop: Int = RD_H264 or RD_HEVC or RD_AV1 or RD_CURSOR_V2 or RD_MONITORS_INFO,
        touchpad: Int = TOUCH_RELATIVE or TOUCH_ABSOLUTE_V1 or TOUCH_ABSOLUTE_V2 or TOUCH_WHEEL or TOUCH_THREE_BUTTONS,
        keyboard: Int = KEY_HID_BOOT or KEY_SCAN_CODES,
        gamepad: Int = PAD_X360 or PAD_DINPUT or PAD_DSU,
        projector: Int = PROJ_SCREEN or PROJ_AUDIO or PROJ_MEDIA_FILES,
        platformWindows: Boolean = true
    ): String {
        val o = JSONObject()
        o.put("touchpad", JSONObject()
            .put("relativeMove", (touchpad and TOUCH_RELATIVE) != 0)
            .put("absolutePositionV1", (touchpad and TOUCH_ABSOLUTE_V1) != 0)
            .put("absolutePositionV2", (touchpad and TOUCH_ABSOLUTE_V2) != 0)
            .put("wheel", (touchpad and TOUCH_WHEEL) != 0)
            .put("threeButtons", (touchpad and TOUCH_THREE_BUTTONS) != 0))
        o.put("keyboard", JSONObject()
            .put("hidBootReport", (keyboard and KEY_HID_BOOT) != 0)
            .put("scanCodes", (keyboard and KEY_SCAN_CODES) != 0))
        o.put("remoteDesktop", JSONObject()
            .put("videoH264", (remoteDesktop and RD_H264) != 0)
            .put("videoHevc", (remoteDesktop and RD_HEVC) != 0)
            .put("videoAv1", (remoteDesktop and RD_AV1) != 0)
            .put("cursorV1", (remoteDesktop and RD_CURSOR_V1) != 0)
            .put("cursorV2", (remoteDesktop and RD_CURSOR_V2) != 0)
            .put("monitorsInfo", (remoteDesktop and RD_MONITORS_INFO) != 0)
            .put("monitorSwitch", (remoteDesktop and RD_MONITOR_SWITCH) != 0)
            .put("audioPcm", (remoteDesktop and RD_AUDIO_PCM) != 0)
            .put("audioAdpcm", (remoteDesktop and RD_AUDIO_ADPCM) != 0)
            .put("audioOpus", (remoteDesktop and RD_AUDIO_OPUS) != 0))
        o.put("gamepad", JSONObject()
            .put("management", (gamepad and PAD_MANAGEMENT) != 0)
            .put("x360Input", (gamepad and PAD_X360) != 0)
            .put("dinputInput", (gamepad and PAD_DINPUT) != 0)
            .put("dsuInput", (gamepad and PAD_DSU) != 0)
            .put("forceFeedback", (gamepad and PAD_FORCE_FEEDBACK) != 0))
        o.put("projector", JSONObject()
            .put("screen", (projector and PROJ_SCREEN) != 0)
            .put("audio", (projector and PROJ_AUDIO) != 0)
            .put("mediaFiles", (projector and PROJ_MEDIA_FILES) != 0))
        o.put("clipboard", JSONObject().put("pasteText", true))
        o.put("mediaKeys", JSONObject().put("consumerControl", true))
        o.put("fileExplorer", JSONObject().put("browse", true))
        o.put("camera", JSONObject().put("uvcForward", true))
        o.put("microphone", JSONObject().put("streamToHost", true))
        o.put("platform", JSONObject()
            .put("windows", platformWindows)
            .put("macos", false))
        return o.toString()
    }
}
