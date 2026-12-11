package com.pcremote

import android.app.Activity
import android.app.AlertDialog
import android.content.Intent
import android.os.Bundle
import android.widget.ArrayAdapter
import android.widget.ListView
import android.widget.Toast
import com.pcremote.net.Connection
import com.pcremote.protocol.LE
import com.pcremote.protocol.MsgType
import com.pcremote.protocol.Packet
import java.io.File

class FileBrowserActivity : Activity() {
    private lateinit var list: ListView
    private var conn: Connection? = null
    private var currentPath = ""
    private val entries = mutableListOf<Triple<Int, Long, String>>()

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        list = ListView(this)
        setContentView(list)
        title = "Remote files"

        val ip = intent.getStringExtra("ip") ?: ""
        val port = intent.getIntExtra("port", 8888)
        val renderer = com.pcremote.render.RemoteRenderer(
            android.view.SurfaceView(this).also { /* placeholder */ }
        )
        conn = Connection(ip, port, renderer)
        conn?.onDirList = { items ->
            runOnUiThread {
                entries.clear(); entries.addAll(items)
                val names = items.map { (if (it.first == 1) "[D] " else "    ") + it.third }
                list.adapter = ArrayAdapter(this, android.R.layout.simple_list_item_1, names)
            }
        }
        conn?.onFileData = { path, data ->
            runOnUiThread {
                val f = File(getExternalFilesDir(null), File(path).name)
                f.writeBytes(data)
                Toast.makeText(this, "saved ${f.absolutePath}", Toast.LENGTH_LONG).show()
            }
        }
        conn?.start()

        list.setOnItemClickListener { _, _, pos, _ ->
            val (type, _, name) = entries[pos]
            val newPath = if (currentPath.endsWith("\\")) currentPath + name else "$currentPath\\$name"
            if (type == 1) openDir(newPath) else download(newPath)
        }

        openDir("")
    }

    private fun openDir(path: String) {
        currentPath = path
        val p = path.toByteArray(Charsets.UTF_8)
        val buf = ByteArray(4 + p.size)
        LE.putU32(buf, 0, p.size)
        p.copyInto(buf, 4)
        conn?.sendListDir(path)
    }

    private fun download(path: String) {
        val p = path.toByteArray(Charsets.UTF_8)
        val buf = ByteArray(4 + p.size)
        LE.putU32(buf, 0, p.size)
        p.copyInto(buf, 4)
        conn?.sendGetFile(path)
        Toast.makeText(this, "downloading...", Toast.LENGTH_SHORT).show()
    }

    override fun onDestroy() {
        super.onDestroy()
        conn?.close()
    }
}