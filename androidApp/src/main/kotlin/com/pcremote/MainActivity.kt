package com.pcremote

import android.app.Activity
import android.app.AlertDialog
import android.content.Intent
import android.os.Bundle
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.GridLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.Switch
import android.widget.Space
import android.widget.TextView
import com.pcremote.net.Connection
import com.pcremote.net.DeviceDiscovery
import com.pcremote.render.CursorOverlay
import com.pcremote.render.RemoteRenderer

class MainActivity : Activity() {

    private lateinit var root: View
    private lateinit var content: FrameLayout
    private lateinit var title: TextView
    private lateinit var backBtn: ImageView
    private lateinit var renderer: RemoteRenderer

    private var connection: Connection? = null
    private var activeTab = 0
    private var desktopOpen = false
    private var zoomScale = 1f
    private var baseW = 0
    private var baseH = 0
    private var cursorNx = 0.5f
    private var cursorNy = 0.5f
    private var isPinching = false
    private var gestureWasPinch = false
    private var lastIp = ""
    private var lastPort = 8888
    private var serverName = ""
    private var serverOnline = false
    private val discoveryStop = java.util.concurrent.atomic.AtomicBoolean(false)

    // touch state (relative movement)
    private var touchStartX = 0f
    private var touchStartY = 0f
    private var touchPrevX = 0f
    private var touchPrevY = 0f
    private var touchStartTime = 0L
    private var twoFingerStart = 0L
    private var twoFingerMoved = false
    private var lastScrollY = Float.NaN

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_main)

        root = findViewById(R.id.root)
        content = findViewById(R.id.content)
        title = findViewById(R.id.title)
        backBtn = findViewById(R.id.btn_back)
        renderer = RemoteRenderer(android.view.SurfaceView(this))

        backBtn.setOnClickListener { closeDesktop() }
        findViewById<View>(R.id.btn_settings).setOnClickListener { selectTab(4) }

        findViewById<View>(R.id.nav_home).setOnClickListener { selectTab(0) }
        findViewById<View>(R.id.nav_gaming).setOnClickListener { selectTab(1) }
        findViewById<View>(R.id.nav_utilities).setOnClickListener { selectTab(2) }
        findViewById<View>(R.id.nav_files).setOnClickListener { selectTab(3) }
        findViewById<View>(R.id.nav_settings).setOnClickListener { selectTab(4) }

        selectTab(0)

        // Keep a beacon listener running so the app always knows whether a PC
        // is up. The server broadcasts every 2 s; if it is off, nothing arrives
        // and the app never auto-connects.
        discoveryStop.set(false)
        DeviceDiscovery().listenForever({ dev ->
            runOnUiThread {
                serverName = dev.name
                lastIp = dev.ip
                lastPort = dev.port
                serverOnline = true
            }
        }, discoveryStop)
    }

    // ------------------------------------------------------------- tabs --

    private fun selectTab(index: Int) {
        activeTab = index
        desktopOpen = false
        zoomScale = 1f
        baseW = 0
        baseH = 0
        cursorNx = 0.5f
        cursorNy = 0.5f
        backBtn.visibility = View.GONE
        title.setPadding(if (index == 0) 48 else 48, 0, 0, 0)

        val navIds = listOf(
            Triple(R.id.nav_home, R.id.nav_home_pill, R.id.nav_home_icon),
            Triple(R.id.nav_gaming, R.id.nav_gaming_pill, R.id.nav_gaming_icon),
            Triple(R.id.nav_utilities, R.id.nav_utilities_pill, R.id.nav_utilities_icon),
            Triple(R.id.nav_files, R.id.nav_files_pill, R.id.nav_files_icon),
            Triple(R.id.nav_settings, R.id.nav_settings_pill, R.id.nav_settings_icon)
        )
        val labelIds = listOf(
            R.id.nav_home_label, R.id.nav_gaming_label, R.id.nav_utilities_label,
            R.id.nav_files_label, R.id.nav_settings_label
        )
        for (i in navIds.indices) {
            val sel = i == index
            findViewById<View>(navIds[i].second).visibility = if (sel) View.VISIBLE else View.INVISIBLE
            findViewById<ImageView>(navIds[i].third).setColorFilter(
                if (sel) getColor(R.color.sd_accent) else getColor(R.color.sd_text_muted))
            findViewById<TextView>(labelIds[i]).setTextColor(
                if (sel) getColor(R.color.sd_accent) else getColor(R.color.sd_text_muted))
            findViewById<TextView>(labelIds[i]).typeface = android.graphics.Typeface.create(
                if (sel) "sans-serif-black" else "sans-serif", android.graphics.Typeface.NORMAL)
        }

        when (index) {
            0 -> { title.text = "Touchpad"; showHome() }
            1 -> { title.text = "Gaming Controller"; showGaming() }
            2 -> { title.text = "Utilities"; showUtilities() }
            3 -> { title.text = "File Manager"; showFiles() }
            4 -> { title.text = "Settings"; showSettings() }
        }
    }

    private fun clearContent() {
        content.removeAllViews()
    }

    // --------------------------------------------------------- home tab --

    private fun showHome() {
        clearContent()
        val v = layoutInflater.inflate(R.layout.tab_home, content, false)
        content.addView(v)

        findViewById<View>(R.id.action_media).setOnClickListener { showMediaSheet() }
        findViewById<View>(R.id.action_power).setOnClickListener { showPowerSheet() }
        findViewById<View>(R.id.action_web).setOnClickListener { toast("Web remote is not available on this host") }
        findViewById<View>(R.id.action_ppt).setOnClickListener { showPptSheet() }
        findViewById<View>(R.id.action_camera).setOnClickListener { toast("Camera remote is not available on this host") }
        findViewById<View>(R.id.action_keyboard).setOnClickListener { showKeyboardSheet() }
        findViewById<View>(R.id.action_full).setOnClickListener { toggleImmersive() }
        findViewById<View>(R.id.action_more).setOnClickListener { showMoreSheet() }

        findViewById<View>(R.id.pill_left).setOnClickListener { clickLeft() }
        findViewById<View>(R.id.pill_middle).setOnClickListener { connection?.sendScroll(-1) }
        findViewById<View>(R.id.pill_right).setOnClickListener { clickRight() }
        findViewById<View>(R.id.btn_connect).setOnClickListener { onConnectPressed() }
        updateConnectionUi()

        wireDesktopControls()
        wireScrollThumb()
    }

    /**
     * Reference behaviour: dragging the scrollbar thumb scrolls the remote PC.
     *
     * The drag is measured in raw screen coordinates on purpose: the thumb
     * moves under the finger, so its own touch frame shifts and a local
     * coordinate would feed back into itself and make the thumb jitter.
     *
     * Two corrections over the first cut:
     *  - travel is measured against the track's content box. The track pads
     *    the thumb by 6dp at each end, so (track.height - thumb.height) ran
     *    12dp long and the thumb rode out through the bottom of the pill.
     *  - the wheel tick is driven by incremental pixel travel, not by the
     *    cumulative finger delta. The old form fired a notch on every
     *    ACTION_MOVE once the drag passed its threshold and could not reverse
     *    direction until the cumulative delta fell back under it.
     */
    private fun wireScrollThumb() {
        // Not every screen has a scroll bar: the desktop screen does not.
        val thumb = findViewById<View>(R.id.scroll_thumb) ?: return
        val track = findViewById<View>(R.id.scroll_track) ?: return
        val density = resources.displayMetrics.density
        val tickPx = 18f * density
        val maxThumbPx = 150f * density
        val minThumbPx = 48f * density
        var startRawY = 0f
        var startTranslation = 0f
        var pendingTravel = 0f

        // The thumb is 150dp tall by default, which is taller than the track in
        // landscape: travel would clamp to zero and the thumb would overflow
        // the pill. Fit it to the track instead.
        track.addOnLayoutChangeListener { v, _, _, _, _, _, _, _, _ ->
            val usable = (v.height - track.paddingTop - track.paddingBottom).toFloat()
            if (usable <= 0f) return@addOnLayoutChangeListener
            val want = minOf(maxThumbPx, maxOf(minThumbPx, usable)).coerceAtMost(usable).toInt()
            val lp = thumb.layoutParams
            if (lp.height == want) return@addOnLayoutChangeListener
            lp.height = want
            thumb.post { thumb.layoutParams = lp }
        }

        thumb.setOnTouchListener { _, ev ->
            when (ev.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    startRawY = ev.rawY
                    startTranslation = thumb.translationY
                    pendingTravel = 0f
                    thumb.parent.requestDisallowInterceptTouchEvent(true)
                    true
                }
                MotionEvent.ACTION_MOVE -> {
                    val travel = (track.height - track.paddingTop - track.paddingBottom - thumb.height)
                        .coerceAtLeast(0).toFloat()
                    val target = (startTranslation + (ev.rawY - startRawY)).coerceIn(0f, travel)
                    pendingTravel += target - thumb.translationY
                    thumb.translationY = target
                    while (pendingTravel >= tickPx) {
                        pendingTravel -= tickPx
                        connection?.sendScroll(1)
                    }
                    while (pendingTravel <= -tickPx) {
                        pendingTravel += tickPx
                        connection?.sendScroll(-1)
                    }
                    true
                }
                MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                    thumb.parent.requestDisallowInterceptTouchEvent(false)
                    true
                }
                else -> true
            }
        }
    }

    // ------------------------------------------------------ utilities tab --


    /**
     * Wire the touchpad and the mouse buttons.
     *
     * Both the home screen and the remote desktop screen carry these views,
     * and each screen inflates its own layout, so the listeners have to be
     * attached per screen. Anything missing is simply skipped.
     */
    private fun wireDesktopControls() {
        findViewById<View>(R.id.touchpad_card)?.setOnTouchListener { v, ev ->
            // The screen lives in a scroll view. Without this the scroller
            // takes the gesture and the pad never sees the move or the up.
            if (ev.actionMasked == MotionEvent.ACTION_DOWN) {
                v.parent?.requestDisallowInterceptTouchEvent(true)
            }
            handleTouch(ev)
        }
        findViewById<View>(R.id.pill_left)?.setOnClickListener { clickLeft() }
        findViewById<View>(R.id.pill_middle)?.setOnClickListener { connection?.sendScroll(-1) }
        findViewById<View>(R.id.pill_right)?.setOnClickListener { clickRight() }
    }

    private fun showUtilities() {
        clearContent()
        val v = layoutInflater.inflate(R.layout.tab_utilities, content, false)
        content.addView(v)
        val grid = findViewById<GridLayout>(R.id.util_grid)
        grid.removeAllViews()

        val items = listOf(
            Quad("Remote Desktop", R.drawable.ic_desktop, R.drawable.bg_circle_blue, R.color.sd_accent) to
                { showDesktop() },
            Quad("Task Manager", R.drawable.ic_task, R.drawable.bg_circle_amber, R.color.sd_warning) to
                { toast("Task Manager is not available on this host") },
            Quad("Power Control", R.drawable.ic_power, R.drawable.bg_circle_red, R.color.sd_danger) to
                { showPowerSheet() },
            Quad("System Terminal", R.drawable.ic_terminal, R.drawable.bg_circle_gray, R.color.sd_text_primary) to
                { toast("System Terminal is not available on this host") },
            Quad("Files", R.drawable.ic_folder, R.drawable.bg_circle_purple, R.color.sd_purple) to
                { openFiles() }
        )
        for ((spec, action) in items) {
            grid.addView(buildUtilityCard(spec.a, spec.b, spec.c, spec.d, action))
        }
    }

    private data class Quad(val a: String, val b: Int, val c: Int, val d: Int)

    private fun buildUtilityCard(label: String, icon: Int, circle: Int, tint: Int, action: () -> Unit): View {
        val card = LinearLayout(this)
        card.orientation = LinearLayout.VERTICAL
        card.gravity = android.view.Gravity.CENTER
        card.setBackgroundResource(R.drawable.bg_utility_card)
        card.elevation = 2f * resources.displayMetrics.density
        card.setOnClickListener { action() }

        val iconBox = FrameLayout(this)
        iconBox.layoutParams = LinearLayout.LayoutParams(44.dp(), 44.dp())
        iconBox.setBackgroundResource(circle)
        val iv = ImageView(this)
        iv.setImageResource(icon)
        iv.setColorFilter(getColor(tint))
        val ip = FrameLayout.LayoutParams(24.dp(), 24.dp())
        ip.gravity = android.view.Gravity.CENTER
        iconBox.addView(iv, ip)
        card.addView(iconBox)

        val sp = Space(this)
        sp.layoutParams = LinearLayout.LayoutParams(1, 10.dp())
        card.addView(sp)

        val tv = TextView(this)
        tv.text = label
        tv.textSize = 14f
        tv.setTypeface(android.graphics.Typeface.create("sans-serif-medium", android.graphics.Typeface.NORMAL))
        tv.setTextColor(getColor(R.color.sd_text_primary))
        tv.gravity = android.view.Gravity.CENTER
        val tp = LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT)
        card.addView(tv, tp)

        val lp = GridLayout.LayoutParams(
            GridLayout.spec(GridLayout.UNDEFINED, 1f),
            GridLayout.spec(GridLayout.UNDEFINED, 1f)
        )
        lp.width = 0
        lp.height = 120.dp()
        lp.setMargins(8, 8, 8, 8)
        card.layoutParams = lp
        return card
    }

    // -------------------------------------------------------- files tab --

    private var filesPath = ""
    private val filesEntries = mutableListOf<Triple<Int, Long, String>>()

    private fun showFiles() {
        clearContent()
        val v = layoutInflater.inflate(R.layout.tab_files, content, false)
        content.addView(v)

        val list = findViewById<android.widget.ListView>(R.id.files_list)
        val pathLabel = findViewById<TextView>(R.id.files_path)
        val status = findViewById<TextView>(R.id.files_status)
        val conn = connection

        fun browse(path: String) {
            filesPath = path
            pathLabel.text = if (path.isEmpty()) "\\" else path
            if (conn == null) {
                status.text = "not connected"
                list.adapter = null
                return
            }
            status.text = "reading…"
            conn.sendListDir(path)
        }

        conn?.onDirList = { items ->
            runOnUiThread {
                filesEntries.clear()
                filesEntries.addAll(items)
                val rows = ArrayList<String>()
                if (filesPath.isNotEmpty()) rows.add("..")
                for (i in items.indices) {
                    val it = items[i]
                    val type = it.first
                    val size = it.second
                    val name = it.third
                    rows.add(if (type == 1) "[D] $name" else "[F] $name  (${size / 1024} KB)")
                }
                list.adapter = android.widget.ArrayAdapter(
                    this, android.R.layout.simple_list_item_1, rows)
                status.text = "${items.size} entries"
            }
        }

        conn?.onFileData = { path, data ->
            runOnUiThread {
                status.text = "downloaded ${data.size} bytes"
                toast("downloaded ${data.size} bytes")
            }
        }

        list.setOnItemClickListener { _, _, pos, _ ->
            val label = (list.adapter as? android.widget.ArrayAdapter<*>)?.getItem(pos)?.toString() ?: return@setOnItemClickListener
            when {
                label == ".." -> browse(parentPath(filesPath))
                label.startsWith("[D]") -> {
                    val name = label.removePrefix("[D] ").trim()
                    browse(if (filesPath.endsWith("\\")) "$filesPath$name" else "$filesPath\\$name")
                }
                else -> {
                    val name = label.removePrefix("[F] ").substringBefore("  (")
                    val full = if (filesPath.endsWith("\\")) "$filesPath$name" else "$filesPath\\$name"
                    status.text = "downloading $name…"
                    connection?.sendGetFile(full)
                }
            }
        }

        findViewById<View>(R.id.files_up).setOnClickListener { browse(parentPath(filesPath)) }
        findViewById<View>(R.id.files_refresh).setOnClickListener { browse(filesPath) }

        browse("")
    }

    private fun parentPath(path: String): String {
        if (path.isEmpty()) return ""
        val trimmed = path.trimEnd('\\')
        val idx = trimmed.lastIndexOf('\\')
        return if (idx <= 0) "" else trimmed.substring(0, idx)
    }

    // ------------------------------------------------------- desktop view --

    private fun showDesktop() {
        android.util.Log.e("PCRemote", "showDesktop: desktopOpen=" + desktopOpen)
        clearContent()
        desktopOpen = true
        backBtn.visibility = View.VISIBLE
        title.text = "Remote Desktop"
        val v = layoutInflater.inflate(R.layout.tab_desktop, content, false)
        content.addView(v)

        val surface = findViewById<android.view.SurfaceView>(R.id.surface)
        // Keep the SurfaceView below the view hierarchy so the cursor
        // overlay (a normal View) is painted on top of the video.
        surface.setZOrderMediaOverlay(false)
        val cursor = findViewById<CursorOverlay>(R.id.cursor)
        val desktopStatus = findViewById<TextView>(R.id.desktop_status)

        // The decoder must follow the SurfaceView that is actually on screen.
        val deskRenderer = RemoteRenderer(surface)
        renderer = deskRenderer
        deskRenderer.onVideoSize = { w, h -> fitSurface(w, h) }
        deskRenderer.onError = { msg -> runOnUiThread { desktopStatus.text = msg } }
        cursor.isClickable = true
        cursor.setOnTouchListener { _, ev -> handleTouch(ev) }
        wireDesktopControls()
        wireScrollThumb()

        // Pinch-to-zoom on the remote screen. The surface and the cursor
        // overlay scale together, so the pointer stays aligned with the
        // pixels it points at.
        val scaleDetector = android.view.ScaleGestureDetector(this,
            object : android.view.ScaleGestureDetector.SimpleOnScaleGestureListener() {
                override fun onScaleBegin(detector: android.view.ScaleGestureDetector): Boolean {
                    isPinching = true
                    gestureWasPinch = true
                    android.util.Log.e("PCRemote", "PINCH begin")
                    return true
                }
                override fun onScale(detector: android.view.ScaleGestureDetector): Boolean {
                    val oldZoom = zoomScale
                    val newZoom = (oldZoom * detector.scaleFactor).coerceIn(1f, 4f)
                    if (newZoom == oldZoom) return true
                    zoomScale = newZoom

                    val surface = findViewById<View>(R.id.surface)
                    val cursor = findViewById<View>(R.id.cursor)

                    // Update view sizes.
                    if (baseW > 0 && baseH > 0) {
                        val zw = (baseW * zoomScale).toInt().coerceAtLeast(1)
                        val zh = (baseH * zoomScale).toInt().coerceAtLeast(1)
                        for (v in arrayOf(surface, cursor)) {
                            if (v == null) continue
                            val lp = v.layoutParams as? FrameLayout.LayoutParams ?: v.layoutParams
                            if (lp.width != zw || lp.height != zh) {
                                lp.width = zw; lp.height = zh
                                if (lp is FrameLayout.LayoutParams) lp.gravity = android.view.Gravity.CENTER
                                v.layoutParams = lp
                            }
                        }
                    }

                    // The zoom is anchored on the PC pointer: the pixel under
                    // it holds its place and the desktop magnifies around it.
                    (cursor as? CursorOverlay)?.setZoom(zoomScale)
                    zoomAtPointer(zoomScale)
                    return true
                }
                override fun onScaleEnd(detector: android.view.ScaleGestureDetector) {
                    isPinching = false
                    android.util.Log.e("PCRemote", "PINCH end scale=" + zoomScale)
                }
            })
        cursor.setOnTouchListener { v, ev ->
            if (ev.actionMasked == MotionEvent.ACTION_DOWN) {
                // A new gesture starts clean: whatever the last one was, this
                // one earns its own verdict.
                gestureWasPinch = false
                v.parent?.requestDisallowInterceptTouchEvent(true)
            }
            scaleDetector.onTouchEvent(ev)
            // A pinch owns the gesture. Nothing reaches the PC while it runs,
            // and the tail of it (a pointer up, then the final up) must not be
            // read as a tap either, so the flag survives until the next down.
            // The desktop pointer stays exactly where it was.
            if (!gestureWasPinch) handleTouch(ev)
            true
        }

        val conn = connection
        if (conn != null) {
            conn.renderer = deskRenderer
            conn.onCursor = { x, y, flags ->
                cursorNx = x; cursorNy = y
                cursor.update(x, y, flags)
                // Follow the pointer, but only when zoomed in: at 1x the view
                // is already fully visible and updatePan is a no-op. Posted to
                // the UI thread because onCursor fires from the socket loop.
                runOnUiThread { updatePan() }
            }
            conn.onCursorShape = { bmp, hx, hy ->
                runOnUiThread { cursor.setShape(bmp, hx, hy) }
            }
            // A fresh overlay starts with no bitmap; ask for the current one.
            conn.sendCursorShapeRequest()
            conn.onConnected = { w, h -> runOnUiThread { desktopStatus.text = "streaming ${w}x$h" } }
            conn.onDisconnected = { r -> runOnUiThread { desktopStatus.text = "disconnected: $r" } }
            deskRenderer.start()
            // The session may already be running: show the live state instead
            // of waiting for a connection event that has been and gone.
            if (conn.videoWidth > 0) {
                desktopStatus.text = "streaming ${conn.videoWidth}x${conn.videoHeight}"
                deskRenderer.configure(conn.videoWidth, conn.videoHeight, conn.codecIndex, null)
            } else {
                desktopStatus.text = "connected - waiting for the first frame"
            }
            // Always ask for a fresh keyframe after (re)building the decoder:
            // the new codec cannot decode P-frames until it has seen an IDR.
            conn.sendKeyframeRequest()
        } else {
            desktopStatus.text = "not connected — go back and tap Connect to PC"
        }
    }

    private fun closeDesktop() {
        if (!desktopOpen) return
        android.util.Log.e("PCRemote", "closeDesktop")
        renderer.stop()
        zoomScale = 1f
        cursorNx = 0.5f
        cursorNy = 0.5f
        selectTab(2)
    }

    // ------------------------------------------------------- settings tab --

    private fun showSettings() {
        clearContent()
        val v = layoutInflater.inflate(R.layout.tab_settings, content, false)
        content.addView(v)

        val toggle = findViewById<TextView>(R.id.btn_conn_toggle)
        val connected = connection != null
        toggle.text = if (connected) "Disconnect from PC" else "Connect to PC"
        toggle.setBackgroundResource(if (connected) R.drawable.bg_disconnect else R.drawable.bg_connect)
        toggle.setOnClickListener {
            if (connection != null) {
                connection?.close()
                connection = null
                showSettings()
            } else {
                onConnectPressed()
            }
        }
        updateConnectionUi()

        val rows = findViewById<LinearLayout>(R.id.rows_conn)
        rows.removeAllViews()
        addSettingRow(rows, "PC Name", serverName.ifEmpty { "Not connected" })
        addSettingRow(rows, "Host IP", lastIp.ifEmpty { "Not connected" })
        addSettingRow(rows, "TCP Port", lastPort.toString())
        addSettingRow(rows, "UDP Screen Port", "8889")

        val prefs = findViewById<LinearLayout>(R.id.rows_prefs)
        prefs.removeAllViews()
        addSwitchRow(prefs, "Auto-Connect to Last PC", true, null)
        addSwitchRow(prefs, "Auto-Reconnect on Loss", true, null)
        addSwitchRow(prefs, "Stream PC Sound", true, null)
    }

    private fun addSettingRow(parent: LinearLayout, label: String, value: String) {
        val row = LinearLayout(this)
        row.orientation = LinearLayout.HORIZONTAL
        row.layoutParams = LinearLayout.LayoutParams(
            LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT)
        row.setPadding(0, 8, 0, 8)
        val l = TextView(this)
        l.text = label
        l.textSize = 13f
        l.setTextColor(getColor(R.color.sd_text_secondary))
        row.addView(l, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f))
        val v = TextView(this)
        v.text = value
        v.textSize = 13f
        v.setTypeface(android.graphics.Typeface.create("sans-serif-black", android.graphics.Typeface.NORMAL))
        v.setTextColor(getColor(R.color.sd_text_primary))
        row.addView(v)
        parent.addView(row)
    }

    private fun addSwitchRow(parent: LinearLayout, label: String, checked: Boolean, onChange: ((Boolean) -> Unit)?) {
        val row = LinearLayout(this)
        row.orientation = LinearLayout.HORIZONTAL
        row.gravity = android.view.Gravity.CENTER_VERTICAL
        row.layoutParams = LinearLayout.LayoutParams(
            LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT)
        row.setPadding(0, 8, 0, 8)
        val l = TextView(this)
        l.text = label
        l.textSize = 13f
        l.setTextColor(getColor(R.color.sd_text_primary))
        row.addView(l, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f))
        val sw = Switch(this)
        sw.isChecked = checked
        sw.setOnCheckedChangeListener { _, v -> onChange?.invoke(v) }
        row.addView(sw)
        parent.addView(row)
    }

    // -------------------------------------------------------- gaming tab --

    private fun showGaming() {
        clearContent()
        val v = layoutInflater.inflate(R.layout.tab_gaming, content, false)
        content.addView(v)

        var buttons = 0
        fun bind(id: Int, mask: Int) {
            findViewById<TextView>(id).setOnTouchListener { _, ev ->
                when (ev.actionMasked) {
                    MotionEvent.ACTION_DOWN, MotionEvent.ACTION_MOVE -> {
                        if (buttons and mask == 0) { buttons = buttons or mask; sendGamepad(buttons) }
                    }
                    MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                        buttons = buttons and mask.inv(); sendGamepad(buttons)
                    }
                }
                true
            }
        }
        bind(R.id.gp_up, 1); bind(R.id.gp_down, 2); bind(R.id.gp_left, 4); bind(R.id.gp_right, 8)
        bind(R.id.gp_a, 16); bind(R.id.gp_b, 32); bind(R.id.gp_x, 64); bind(R.id.gp_y, 128)
        bind(R.id.gp_lb, 256); bind(R.id.gp_rb, 512)
        bind(R.id.gp_select, 1024); bind(R.id.gp_start, 2048)
    }

    private fun sendGamepad(buttons: Int) {
        val p = ByteArray(4)
        com.pcremote.protocol.LE.putU32(p, 0, buttons)
        connection?.sendGamepadButtons(buttons)
    }

    // ---------------------------------------------------------- connect --

    /**
     * "Connect to PC" auto-detects a running server through the UDP beacon.
     * If no beacon arrives (server off) it falls back to the manual dialog.
     */
    private fun onConnectPressed() {
        if (serverOnline && lastIp.isNotEmpty()) {
            connect(lastIp, lastPort)
            return
        }
        toast("looking for a PC on this network…")
        Thread {
            // 1. Give the UDP beacon a chance to arrive.
            var waited = 0
            while (waited < 1200 && !serverOnline) {
                try { Thread.sleep(200) } catch (_: InterruptedException) { break }
                waited += 200
            }
            if (serverOnline && lastIp.isNotEmpty()) {
                val ip = lastIp; val port = lastPort
                runOnUiThread { connect(ip, port) }
                return@Thread
            }
            // 2. No beacon (or the phone cannot see broadcasts): probe the
            //    default gateway and the last known host directly.
            val candidates = ArrayList<String>()
            // Loopback first: the server can be on this machine (an emulator
            // with a reverse tunnel, or a local test run).
            candidates.add("127.0.0.1")
            if (lastIp.isNotEmpty()) candidates.add(lastIp)
            defaultGateway()?.let { if (!candidates.contains(it)) candidates.add(it) }
            var hit = probeServer(candidates, lastPort, 800)
            // 3. Still nothing: sweep the local subnet, like the reference app's
            //    host scanner does.
            if (hit == null) hit = scanSubnet(lastPort, 350)
            runOnUiThread {
                if (hit != null) connect(hit, lastPort)
                else showConnectDialog()
            }
        }.start()
    }

    /** The device's own IPv4 address, used to derive the local subnet. */
    private fun localIPv4(): String? {
        return try {
            for (ni in java.net.NetworkInterface.getNetworkInterfaces()) {
                for (a in ni.inetAddresses) {
                    if (a is java.net.Inet4Address && !a.isLoopbackAddress) return a.hostAddress
                }
            }
            null
        } catch (_: Throwable) { null }
    }

    /** Sweep the /24 the phone is on for a host serving our port. */
    private fun scanSubnet(port: Int, timeoutMs: Int): String? {
        val local = localIPv4() ?: return null
        val prefix = local.substringBeforeLast('.')
        val pool = java.util.concurrent.Executors.newFixedThreadPool(32)
        val hits = java.util.concurrent.ConcurrentLinkedQueue<String>()
        val latch = java.util.concurrent.CountDownLatch(254)
        for (i in 1..254) {
            val ip = "$prefix.$i"
            pool.execute {
                try {
                    val s = java.net.Socket()
                    s.connect(java.net.InetSocketAddress(ip, port), timeoutMs)
                    s.close()
                    hits.add(ip)
                } catch (_: Throwable) { }
                latch.countDown()
            }
        }
        try { latch.await(8, java.util.concurrent.TimeUnit.SECONDS) } catch (_: InterruptedException) { }
        pool.shutdownNow()
        return hits.firstOrNull()
    }

    /** Default IPv4 gateway, read from the kernel routing table. */
    private fun defaultGateway(): String? {
        return try {
            val lines = java.io.File("/proc/net/route").readLines()
            for (line in lines.drop(1)) {
                val p = line.trim().split(Regex("\\s+"))
                if (p.size > 2 && p[0] == "00000000") {
                    val b = p[2].toLong(16)
                    val ip = "${b and 0xFF}.${(b shr 8) and 0xFF}.${(b shr 16) and 0xFF}.${(b shr 24) and 0xFF}"
                    if (ip != "0.0.0.0") return ip
                }
            }
            null
        } catch (_: Throwable) { null }
    }

    /** Returns the first host that answers on the server port, or null. */
    private fun probeServer(candidates: List<String>, port: Int, timeoutMs: Int): String? {
        for (ip in candidates) {
            try {
                val s = java.net.Socket()
                s.connect(java.net.InetSocketAddress(ip, port), timeoutMs)
                s.close()
                return ip
            } catch (_: Throwable) { }
        }
        return null
    }

    private fun showConnectDialog() {
        val pad = LinearLayout(this)
        pad.orientation = LinearLayout.VERTICAL
        pad.setPadding(48, 32, 48, 8)
        val ip = EditText(this)
        ip.hint = "PC IP"
        ip.setText(lastIp)
        val port = EditText(this)
        port.hint = "Port"
        port.setText(lastPort.toString())
        pad.addView(ip)
        pad.addView(port)
        AlertDialog.Builder(this)
            .setTitle("Connect to PC")
            .setView(pad)
            .setPositiveButton("Connect") { _, _ ->
                val i = ip.text.toString().trim()
                val p = port.text.toString().toIntOrNull() ?: 8888
                if (i.isNotEmpty()) connect(i, p)
            }
            .setNegativeButton("Cancel", null)
            .show()
    }

    private fun connect(ip: String, port: Int) {
        lastIp = ip
        lastPort = port
        connection?.close()
        renderer.stop()
        connection = null

        val conn = Connection(ip, port, renderer)
        renderer.start()
        conn.onConnected = { w, h ->
            runOnUiThread {
                toast("streaming ${w}x$h")
                updateConnectionUi()
            }
        }
        conn.onDisconnected = { r ->
            runOnUiThread {
                toast("disconnected: $r")
                connection = null
                updateConnectionUi()
            }
        }
        conn.onCursor = { x, y, flags ->
            findViewById<CursorOverlay>(R.id.cursor)?.update(x, y, flags)
        }
        connection = conn
        conn.start()
        updateConnectionUi()
    }

    /**
     * Reflect the live connection state in the UI:
     *  - Home tab: the "Connect to PC" button disappears while connected
     *  - Settings: the button turns into a red "Disconnect from PC"
     */
    private fun updateConnectionUi() {
        val connected = connection != null
        val connectBtn = findViewById<View>(R.id.btn_connect)
        if (connectBtn != null) connectBtn.visibility = if (connected) View.GONE else View.VISIBLE

        val toggle = findViewById<TextView>(R.id.btn_conn_toggle)
        if (toggle != null) {
            toggle.text = if (connected) "Disconnect from PC" else "Connect to PC"
            toggle.setBackgroundResource(if (connected) R.drawable.bg_disconnect else R.drawable.bg_connect)
        }
    }

    private fun openFiles() {
        val i = Intent(this, FileBrowserActivity::class.java)
        i.putExtra("ip", lastIp)
        i.putExtra("port", lastPort)
        startActivity(i)
    }

    // ------------------------------------------------------------ input --

    private fun clickLeft() {
        val conn = connection ?: run { showConnectDialog(); return }
        conn.sendMouseAbs(conn.cursorX, conn.cursorY, 1)
        conn.sendMouseAbs(conn.cursorX, conn.cursorY, 0)
    }

    private fun clickRight() {
        val conn = connection ?: run { showConnectDialog(); return }
        conn.sendMouseAbs(conn.cursorX, conn.cursorY, 2)
        conn.sendMouseAbs(conn.cursorX, conn.cursorY, 0)
    }

    private fun sendMedia(key: Int) {
        connection?.sendMediaKey(key)
    }

    private var lastTapTime = 0L

    private fun handleTouch(ev: MotionEvent): Boolean {
        val conn = connection ?: run { showConnectDialog(); return true }
        android.util.Log.e("PCRemote", "TOUCH action=" + ev.actionMasked + " x=" + ev.x + " y=" + ev.y)

        if (ev.pointerCount >= 2) {
            val y = (ev.getY(0) + ev.getY(1)) * 0.5f
            when (ev.actionMasked) {
                MotionEvent.ACTION_POINTER_DOWN -> {
                    lastScrollY = y; twoFingerStart = System.currentTimeMillis(); twoFingerMoved = false
                }
                MotionEvent.ACTION_MOVE -> {
                    if (!lastScrollY.isNaN()) {
                        val dy = y - lastScrollY
                        if (kotlin.math.abs(dy) > 24f) {
                            conn.sendScroll(if (dy < 0) 1 else -1)
                            lastScrollY = y
                            twoFingerMoved = true
                        }
                    }
                }
                MotionEvent.ACTION_POINTER_UP, MotionEvent.ACTION_UP -> {
                    if (!twoFingerMoved && System.currentTimeMillis() - twoFingerStart < 300) {
                        conn.sendMouseAbs(conn.cursorX, conn.cursorY, 2)
                        conn.sendMouseAbs(conn.cursorX, conn.cursorY, 0)
                    }
                    lastScrollY = Float.NaN
                }
            }
            return true
        }

        val nx = ev.x
        val ny = ev.y
        when (ev.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                touchStartX = nx; touchStartY = ny
                touchPrevX = nx; touchPrevY = ny
                touchStartTime = System.currentTimeMillis()
            }
            MotionEvent.ACTION_MOVE -> {
                val pcDx = (nx - touchPrevX) * (1280f / 860f) / zoomScale
                val pcDy = (ny - touchPrevY) * (1024f / 688f) / zoomScale
                if (pcDx != 0f || pcDy != 0f) conn.sendMouseRel(pcDx.toInt(), pcDy.toInt())
                touchPrevX = nx
                touchPrevY = ny
            }
            MotionEvent.ACTION_UP -> {
                val dx = kotlin.math.abs(nx - touchStartX)
                val dy = kotlin.math.abs(ny - touchStartY)
                val dt = System.currentTimeMillis() - touchStartTime
                android.util.Log.e("PCRemote", "UP dx=" + dx + " dy=" + dy + " dt=" + dt)
                if (dx < 12f && dy < 12f) {
                    // A short tap is a left click, a long press is a right
                    // click. The old code only clicked inside a 300 ms
                    // window, so a normal tap on a slow device did nothing.
                    val button = if (dt >= 400L) 2 else 1
                    conn.sendMouseAbs(conn.cursorX, conn.cursorY, button)
                    conn.sendMouseAbs(conn.cursorX, conn.cursorY, 0)
                    lastTapTime = System.currentTimeMillis()
                }
            }
        }
        return true
    }

    // ----------------------------------------------------------- sheets --

    private fun showMediaSheet() {
        val labels = arrayOf("Play / Pause", "Next track", "Previous track", "Stop", "Volume up", "Volume down")
        val keys = intArrayOf(0, 1, 2, 3, 4, 5)
        AlertDialog.Builder(this)
            .setTitle("Media")
            .setItems(labels) { _, which ->
                when (which) {
                    4 -> connection?.sendVolume(1)    // volume up  (system mixer)
                    5 -> connection?.sendVolume(-1)   // volume down
                    else -> sendMedia(keys[which])
                }
            }
            .show()
    }

    private fun showPowerSheet() {
        val labels = arrayOf("Sleep", "Shutdown", "Reboot")
        val actions = arrayOf(0, 1, 2)
        AlertDialog.Builder(this)
            .setTitle("Power")
            .setItems(labels) { _, which -> connection?.sendPower(actions[which]) }
            .show()
    }

    private fun showPptSheet() {
        val labels = arrayOf("Next slide", "Previous slide", "Toggle black screen")
        val vks = intArrayOf(0x22, 0x21, 0x20)
        AlertDialog.Builder(this)
            .setTitle("Presentation")
            .setItems(labels) { _, which ->
                val conn = connection ?: return@setItems
                conn.sendKey(vks[which], true); conn.sendKey(vks[which], false)
            }
            .show()
    }

    private fun showKeyboardSheet() {
        val labels = arrayOf("Enter", "Tab", "Esc", "Backspace", "Space")
        val vks = intArrayOf(0x0D, 0x09, 0x1B, 0x08, 0x20)
        AlertDialog.Builder(this)
            .setTitle("Keyboard")
            .setItems(labels) { _, which ->
                val conn = connection ?: return@setItems
                conn.sendKey(vks[which], true); conn.sendKey(vks[which], false)
            }
            .show()
    }

    private fun showMoreSheet() {
        val labels = arrayOf("Full screen", "Disconnect", "About")
        AlertDialog.Builder(this)
            .setTitle("More")
            .setItems(labels) { _, which ->
                when (which) {
                    0 -> toggleImmersive()
                    1 -> { connection?.close(); connection = null }
                    2 -> toast("PC Remote clone — Monect-compatible stack")
                }
            }
            .show()
    }

    private fun toggleImmersive() {
        val decor = window.decorView
        decor.systemUiVisibility = if (decor.systemUiVisibility and View.SYSTEM_UI_FLAG_FULLSCREEN != 0)
            View.SYSTEM_UI_FLAG_LAYOUT_STABLE
        else
            View.SYSTEM_UI_FLAG_LAYOUT_STABLE or View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION or
            View.SYSTEM_UI_FLAG_FULLSCREEN or View.SYSTEM_UI_FLAG_HIDE_NAVIGATION or
            View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
    }

    // ------------------------------------------------------------ misc --

    private fun applyZoom() {
        if (baseW <= 0 || baseH <= 0) return
        val surface = findViewById<View>(R.id.surface) ?: return
        val cursor = findViewById<View>(R.id.cursor)
        val zw = (baseW * zoomScale).toInt().coerceAtLeast(1)
        val zh = (baseH * zoomScale).toInt().coerceAtLeast(1)
        for (v in arrayOf(surface, cursor)) {
            if (v == null) continue
            val lp = v.layoutParams as? FrameLayout.LayoutParams ?: v.layoutParams
            if (lp.width != zw || lp.height != zh) {
                lp.width = zw; lp.height = zh
                if (lp is FrameLayout.LayoutParams) lp.gravity = android.view.Gravity.CENTER
                v.layoutParams = lp
            }
        }
        updatePan()
        (cursor as? CursorOverlay)?.setZoom(zoomScale)
        android.util.Log.e("PCRemote", "ZOOM scale=$zoomScale size=${zw}x$zh")
    }

    /**
     * Zoom anchored on the PC pointer: the pixel under the pointer keeps its
     * place on the glass while the desktop magnifies around it, at every zoom
     * level including the first pinch from the default fit.
     *
     * The required translation is solved rather than accumulated:
     *
     *     sx = (cw - vwOld)/2 + pxOld + nx * vwOld     where it is now
     *     px = sx - (cw - vw)/2 - nx * vw              where it must go
     *
     * which reduces to (0.5 - nx) * (vw - cw) â€” always inside the no-gap clamp,
     * so the anchor never has to be abandoned at small zoom to stay legal.
     *
     * Sizes come off the view, not off the zoom number: a layout pass is
     * queued, so measuring `baseW * oldZoom` while the view is still an
     * earlier size is what produced the sideways creep.
     */
    private fun zoomAtPointer(newZoom: Float) {
        if (baseW <= 0 || baseH <= 0) return
        val surface = findViewById<View>(R.id.surface) ?: return
        val cursor = findViewById<View>(R.id.cursor)
        val container = surface.parent as? View ?: return
        val cw = container.width.toFloat().coerceAtLeast(1f)
        val ch = container.height.toFloat().coerceAtLeast(1f)

        val pxOld = surface.translationX
        val pyOld = surface.translationY
        val vwOld = surface.width.toFloat().coerceAtLeast(1f)
        val vhOld = surface.height.toFloat().coerceAtLeast(1f)
        val vw = (baseW * newZoom).toInt().toFloat().coerceAtLeast(1f)
        val vh = (baseH * newZoom).toInt().toFloat().coerceAtLeast(1f)

        // Where the pointer sits on the glass right now.
        val sx = (cw - vwOld) / 2f + pxOld + cursorNx * vwOld
        val sy = (ch - vhOld) / 2f + pyOld + cursorNy * vhOld

        // The translation that puts that same screen point back under the
        // pointer once the view has been resized.
        var px = sx - (cw - vw) / 2f - cursorNx * vw
        var py = sy - (ch - vh) / 2f - cursorNy * vh

        // Agree with updatePan about the screen edge. If holding the anchor
        // would leave the pointer closer to the edge than the follow inset,
        // give it the inset now; two rules that disagree would make the
        // picture jump on the next cursor packet, thirty times a second.
        val inset = pointerInset(cw, ch)
        val px2 = (cw - vw) / 2f + px + cursorNx * vw
        val py2 = (ch - vh) / 2f + py + cursorNy * vh
        if (px2 < inset) px += inset - px2
        else if (px2 > cw - inset) px -= px2 - (cw - inset)
        if (py2 < inset) py += inset - py2
        else if (py2 > ch - inset) py -= py2 - (ch - inset)

        // Never reveal empty space past the image edge. The view is centred by
        // gravity, so translation 0 is the centred position and the legal
        // travel is half the overflow on either side.
        val dx = kotlin.math.abs(vw - cw) / 2f
        val dy = kotlin.math.abs(vh - ch) / 2f
        px = px.coerceIn(-dx, dx)
        py = py.coerceIn(-dy, dy)
        if (newZoom <= 1.01f) {
            px = 0f; py = 0f
        }

        surface.translationX = px
        surface.translationY = py
        cursor?.translationX = px
        cursor?.translationY = py
    }

    /**
     * Edge-follow: when zoomed in, the view slides only far enough to keep the
     * PC pointer inside the screen. Inside the middle band it does not move at
     * all.
     *
     * The earlier form centred the pointer on every cursor packet. Packets
     * arrive about thirty times a second, so the moment a pinch finished the
     * next packet overwrote the zoom translation with a centring one and the
     * picture jumped sideways by (0.5 - nx) * vw â€” two thirds of a screen at
     * 3x with the pointer near an edge. That jump was the reported bug; the
     * pinch arithmetic was never the problem.
     */
    private fun updatePan() {
        val surface = findViewById<View>(R.id.surface) ?: return
        val cursor = findViewById<View>(R.id.cursor)
        if (baseW <= 0 || baseH <= 0) return
        val container = surface.parent as? View ?: return
        val cw = container.width.toFloat().coerceAtLeast(1f)
        val ch = container.height.toFloat().coerceAtLeast(1f)

        if (zoomScale <= 1.01f) {
            surface.translationX = 0f
            surface.translationY = 0f
            cursor?.translationX = 0f
            cursor?.translationY = 0f
            return
        }

        val vw = baseW * zoomScale
        val vh = baseH * zoomScale
        var px = surface.translationX
        var py = surface.translationY

        // Where the pointer is on the glass right now. The view is laid out
        // with gravity CENTER, so translation 0 is the centred position.
        val sx = (cw - vw) / 2f + px + cursorNx * vw
        val sy = (ch - vh) / 2f + py + cursorNy * vh
        val inset = pointerInset(cw, ch)
        if (sx < inset) px += inset - sx
        else if (sx > cw - inset) px -= sx - (cw - inset)
        if (sy < inset) py += inset - sy
        else if (sy > ch - inset) py -= sy - (ch - inset)

        // Don't reveal empty space past the image edge: the legal travel is
        // half the overflow on either side of the centred position.
        val dx = kotlin.math.abs(vw - cw) / 2f
        val dy = kotlin.math.abs(vh - ch) / 2f
        px = px.coerceIn(-dx, dx)
        py = py.coerceIn(-dy, dy)

        surface.translationX = px
        surface.translationY = py
        cursor?.translationX = px
        cursor?.translationY = py
    }

    /** Margin kept between the pointer and the screen edge when following. */
    private fun pointerInset(cw: Float, ch: Float) = 0.06f * minOf(cw, ch)

    private fun fitSurface(videoW: Int, videoH: Int) {
        if (videoW <= 0 || videoH <= 0) return
        root.post {
            val container = findViewById<View>(R.id.surface)?.parent as? View ?: return@post
            val rw = container.width
            val rh = container.height
            if (rw == 0 || rh == 0) return@post
            val scale = minOf(rw.toFloat() / videoW, rh.toFloat() / videoH)
            baseW = (videoW * scale).toInt()
            baseH = (videoH * scale).toInt()
            applyZoom()
        }
    }

    private fun Int.dp(): Int = (this * resources.displayMetrics.density).toInt()

    private fun toast(msg: String) = runOnUiThread {
        android.widget.Toast.makeText(this, msg, android.widget.Toast.LENGTH_SHORT).show()
    }

    override fun onDestroy() {
        super.onDestroy()
        connection?.close()
        renderer.stop()
    }
}
