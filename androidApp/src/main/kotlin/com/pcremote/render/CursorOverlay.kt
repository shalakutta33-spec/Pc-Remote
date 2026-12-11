package com.pcremote.render

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Path
import android.util.AttributeSet
import android.view.View

/**
 * Pointer overlay. Desktop Duplication does not include the cursor in the
 * captured frame — the server reports its position on a separate channel, so
 * the client draws it here, above the SurfaceView.
 *
 * Coordinates arrive normalised to the captured monitor (0..1).
 */
class CursorOverlay @JvmOverloads constructor(
    context: Context,
    attrs: AttributeSet? = null
) : View(context, attrs) {

    @Volatile private var nx = 0.5f
    @Volatile private var ny = 0.5f
    @Volatile private var visible = false

    private val fill = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.FILL
        color = Color.WHITE
    }
    private val stroke = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeWidth = 3f
        color = Color.BLACK
    }
    private val arrow = Path()

    // The host's pointer bitmap. Null until the host sends one, in which case
    // the drawn arrow below is the fallback.
    @Volatile private var shape: android.graphics.Bitmap? = null
    @Volatile private var hotX = 0
    @Volatile private var hotY = 0
    private val shapePaint = Paint()
    private val shapeDst = android.graphics.RectF()

    // Cached enlargement of the host bitmap. Canvas' own scaling is bilinear,
    // which turns a 32px pointer into mush at 4x; a Catmull-Rom pass keeps the
    // edge of the shape defined. Rebuilt only when the source bitmap or the
    // quantised target size changes, never once per frame.
    private var scaled: android.graphics.Bitmap? = null
    private var scaledFrom: android.graphics.Bitmap? = null

    // The host sends the pointer at its native size, which is small on a phone
    // panel. Drawn up a third, hotspot scaled with it so the tip stays on the
    // pixel it points at.
    private val shapeScale = 1.35f

    // Screen magnification. The desktop grows under the pointer, so the pointer
    // grows with it: at 2x it is drawn twice the size, as if it were part of
    // the magnified image.
    @Volatile private var zoomFactor = 1f

    fun setZoom(z: Float) {
        if (z == zoomFactor) return
        zoomFactor = z
        postInvalidate()
    }

    init {
        // Never swallow touches meant for the video surface.
        isClickable = false
        isFocusable = false
    }

    fun update(x: Float, y: Float, flags: Int) {
        nx = x.coerceIn(0f, 1f)
        ny = y.coerceIn(0f, 1f)
        // CURSOR_SHOWING
        visible = (flags and 0x1) != 0
        postInvalidate()
    }

    /**
     * Install the pointer bitmap the host is showing. Draw coordinates are the
     * hotspot, so the image is offset by the hotspot the PC reported.
     */
    fun setShape(bitmap: android.graphics.Bitmap?, hotspotX: Int, hotspotY: Int) {
        shape = bitmap
        hotX = hotspotX
        hotY = hotspotY
        postInvalidate()
    }

    override fun onTouchEvent(event: android.view.MotionEvent): Boolean = false

    private fun cachedScale(src: android.graphics.Bitmap, w: Int, h: Int): android.graphics.Bitmap {
        val c = scaled
        if (c != null && scaledFrom === src && c.width == w && c.height == h) return c
        val made = if (src.width == w && src.height == h) src else upscale(src, w, h)
        scaled = made
        scaledFrom = src
        return made
    }

    /**
     * Catmull-Rom bicubic resize on premultiplied alpha.
     *
     * Bilinear only blends four neighbours, so an edge spanning one source
     * pixel smears across the whole step and a 4x enlargement reads as blocks.
     * The cubic kernel reaches two pixels either side and reconstructs a clean
     * ramp instead. Premultiplying first keeps the black of the transparent
     * border out of the colour channels, which would otherwise leave a fringe.
     */
    private fun upscale(src: android.graphics.Bitmap, dw: Int, dh: Int): android.graphics.Bitmap {
        val sw = src.width
        val sh = src.height
        val inPx = IntArray(sw * sh)
        src.getPixels(inPx, 0, sw, 0, 0, sw, sh)

        for (i in inPx.indices) {
            val p = inPx[i]
            val a = p ushr 24
            if (a == 0) { inPx[i] = 0; continue }
            val r = ((p shr 16) and 0xFF) * a / 255
            val g = ((p shr 8) and 0xFF) * a / 255
            val b = (p and 0xFF) * a / 255
            inPx[i] = (a shl 24) or (r shl 16) or (g shl 8) or b
        }

        // Horizontal pass, source width -> target width, row by row.
        val mid = IntArray(dw * sh)
        val xs = FloatArray(dw)
        for (x in 0 until dw) xs[x] = (x + 0.5f) * sw / dw - 0.5f
        for (y in 0 until sh) {
            val row = y * sw
            val out = y * dw
            for (x in 0 until dw) {
                val s = xs[x]
                val base = kotlin.math.floor(s).toInt()
                var a = 0f; var r = 0f; var g = 0f; var b = 0f
                for (k in -1..2) {
                    val wgt = catmull(s - (base + k))
                    if (wgt == 0f) continue
                    val p = inPx[row + (base + k).coerceIn(0, sw - 1)]
                    a += wgt * ((p ushr 24) and 0xFF)
                    r += wgt * ((p shr 16) and 0xFF)
                    g += wgt * ((p shr 8) and 0xFF)
                    b += wgt * (p and 0xFF)
                }
                mid[out + x] = (clamp8(a) shl 24) or (clamp8(r) shl 16) or
                    (clamp8(g) shl 8) or clamp8(b)
            }
        }

        // Vertical pass into the result, then back to straight alpha.
        val outPx = IntArray(dw * dh)
        val ys = FloatArray(dh)
        for (y in 0 until dh) ys[y] = (y + 0.5f) * sh / dh - 0.5f
        for (y in 0 until dh) {
            val s = ys[y]
            val base = kotlin.math.floor(s).toInt()
            val out = y * dw
            for (x in 0 until dw) {
                var a = 0f; var r = 0f; var g = 0f; var b = 0f
                for (k in -1..2) {
                    val wgt = catmull(s - (base + k))
                    if (wgt == 0f) continue
                    val p = mid[(base + k).coerceIn(0, sh - 1) * dw + x]
                    a += wgt * ((p ushr 24) and 0xFF)
                    r += wgt * ((p shr 16) and 0xFF)
                    g += wgt * ((p shr 8) and 0xFF)
                    b += wgt * (p and 0xFF)
                }
                val ai = clamp8(a)
                if (ai == 0) { outPx[out + x] = 0; continue }
                outPx[out + x] = (ai shl 24) or
                    (unpremul(clamp8(r), ai) shl 16) or
                    (unpremul(clamp8(g), ai) shl 8) or
                    unpremul(clamp8(b), ai)
            }
        }
        return android.graphics.Bitmap.createBitmap(outPx, dw, dh, android.graphics.Bitmap.Config.ARGB_8888)
    }

    /** Catmull-Rom kernel, support 2.0. */
    private fun catmull(t: Float): Float {
        val x = if (t < 0f) -t else t
        return when {
            x <= 1f -> 1.5f * x * x * x - 2.5f * x * x + 1f
            x < 2f -> -0.5f * x * x * x + 2.5f * x * x - 4f * x + 2f
            else -> 0f
        }
    }

    private fun clamp8(v: Float): Int = if (v <= 0f) 0 else if (v >= 255f) 255 else v.toInt()

    // The cubic kernel rings, so a premultiplied channel can come out slightly
    // above its alpha. Without the ceiling that overflows into the next byte.
    private fun unpremul(v: Int, a: Int): Int = minOf(255, v * 255 / a)

    override fun onDraw(canvas: Canvas) {
        super.onDraw(canvas)
        if (!visible || width == 0 || height == 0) return

        val x = nx * width
        val y = ny * height

        // The PC's own bitmap when one has arrived: hand over a link, I-beam
        // over text, resize arrows on a window edge, exactly as on the desktop.
        val bmp = shape
        if (bmp != null) {
            val s = shapeScale * zoomFactor
            val qw = (((bmp.width * s).toInt() + 7) / 8 * 8).coerceIn(1, 512)
            val qh = (((bmp.height * s).toInt() + 7) / 8 * 8).coerceIn(1, 512)
            val drawn = cachedScale(bmp, qw, qh)
            val sx = drawn.width.toFloat() / bmp.width
            val sy = drawn.height.toFloat() / bmp.height
            val left = x - hotX * sx
            val top = y - hotY * sy
            shapeDst.set(left, top, left + drawn.width, top + drawn.height)
            canvas.drawBitmap(drawn, null, shapeDst, shapePaint)
            return
        }

        val s = (1.0f + 0.15f * resources.displayMetrics.scaledDensity) * zoomFactor

        arrow.reset()
        arrow.moveTo(x, y)
        arrow.lineTo(x, y + 18f * s)
        arrow.lineTo(x + 4.5f * s, y + 13.5f * s)
        arrow.lineTo(x + 8.5f * s, y + 21f * s)
        arrow.lineTo(x + 11f * s, y + 19.5f * s)
        arrow.lineTo(x + 7f * s, y + 12f * s)
        arrow.lineTo(x + 13f * s, y + 12f * s)
        arrow.close()

        canvas.drawPath(arrow, fill)
        canvas.drawPath(arrow, stroke)
    }
}
