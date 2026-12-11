package com.pcremote

import android.app.Activity
import android.os.Bundle
import android.view.MotionEvent
import android.widget.Button
import android.widget.Toast
import com.pcremote.net.Connection
import com.pcremote.protocol.LE
import com.pcremote.protocol.MsgType
import com.pcremote.protocol.Packet

class GamepadActivity : Activity() {
    private var conn: Connection? = null
    private var buttons = 0

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_gamepad)

        val ip = intent.getStringExtra("ip") ?: ""
        val port = intent.getIntExtra("port", 8888)
        val renderer = com.pcremote.render.RemoteRenderer(
            android.view.SurfaceView(this)
        )
        conn = Connection(ip, port, renderer)
        conn?.start()

        // D-pad
        bind(R.id.btn_up, 1)
        bind(R.id.btn_down, 2)
        bind(R.id.btn_left, 4)
        bind(R.id.btn_right, 8)
        // Face buttons
        bind(R.id.btn_a, 16)
        bind(R.id.btn_b, 32)
        bind(R.id.btn_x, 64)
        bind(R.id.btn_y, 128)
        // Shoulders
        bind(R.id.btn_lb, 256)
        bind(R.id.btn_rb, 512)
        // Start/Select
        bind(R.id.btn_start, 1024)
        bind(R.id.btn_select, 2048)

        findViewById<Button>(R.id.btn_exit).setOnClickListener { finish() }
    }

    private fun bind(id: Int, mask: Int) {
        val b = findViewById<Button>(id)
        b.setOnTouchListener { _, ev ->
            when (ev.actionMasked) {
                MotionEvent.ACTION_DOWN, MotionEvent.ACTION_MOVE -> {
                    if ((buttons and mask) == 0) { buttons = buttons or mask; send() }
                }
                MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                    buttons = buttons and mask.inv(); send()
                }
            }
            true
        }
    }

    private fun send() {
        val p = ByteArray(4)
        LE.putU32(p, 0, buttons)
        conn?.sendGamepadButtons(buttons)
    }

    override fun onDestroy() {
        super.onDestroy()
        conn?.close()
    }
}