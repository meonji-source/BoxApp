package dev.box

import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.asAndroidBitmap
import androidx.compose.ui.graphics.drawscope.CanvasDrawScope
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.scale
import androidx.compose.ui.graphics.Canvas
import androidx.compose.ui.unit.Density
import androidx.compose.ui.unit.LayoutDirection

/**
 * The device's own logo (the Xiaomi squircle with its monogram), which stands for the hardware Box runs on. It is the first thing on the
 * screen and stays there through the whole start-up: the start-up screen draws it, and the same picture is given to the guest as the
 * firmware's boot logo (/sys/firmware/acpi/bgrt) so Plymouth's bgrt theme draws it again in the same place. Drawn in a 120 x 120 box.
 */
object XiaomiLogo {
    private val Accent = Color(0xFFFF6900)

    private val shell = Path().apply {
        moveTo(60f, 8f)
        cubicTo(96f, 8f, 112f, 24f, 112f, 60f); cubicTo(112f, 96f, 96f, 112f, 60f, 112f)
        cubicTo(24f, 112f, 8f, 96f, 8f, 60f); cubicTo(8f, 24f, 24f, 8f, 60f, 8f)
        close()
    }
    private val glyph = Path().apply {
        moveTo(34f, 80f); lineTo(34f, 44f)
        cubicTo(34f, 41.7909f, 35.7909f, 40f, 38f, 40f); lineTo(61f, 40f)
        cubicTo(69.8366f, 40f, 76f, 46.1634f, 76f, 55f); lineTo(76f, 80f); lineTo(65f, 80f); lineTo(65f, 56f)
        cubicTo(65f, 51.5817f, 62.4183f, 49f, 58f, 49f); lineTo(45f, 49f); lineTo(45f, 80f); lineTo(34f, 80f)
        close()
    }

    /** The logo in a square of [px] pixels with its corner at (0, 0). */
    fun DrawScope.drawLogo(px: Float) {
        scale(px / 120f, pivot = Offset.Zero) {
            drawPath(shell, Color.White)
            drawPath(glyph, Color.Black)
            drawRect(Color.Black, Offset(51f, 57f), Size(8f, 23f))
            drawRect(Color.Black, Offset(81f, 40f), Size(10f, 40f))
            drawRect(Accent, Offset(81f, 40f), Size(10f, 6f))
        }
    }

    /** The logo on black, [px] pixels square. */
    fun render(px: Int): ImageBitmap {
        val img = ImageBitmap(px, px)
        CanvasDrawScope().draw(Density(1f), LayoutDirection.Ltr, Canvas(img), Size(px.toFloat(), px.toFloat())) {
            drawRect(Color.Black)
            drawLogo(px.toFloat())
        }
        return img
    }

    /** The same picture as an uncompressed 24-bit BMP, the format the firmware's BGRT table holds. */
    fun bmp(px: Int): ByteArray {
        val bmp = render(px).asAndroidBitmap()
        val pixels = IntArray(px * px)
        bmp.getPixels(pixels, 0, px, 0, 0, px, px)
        val row = (px * 3 + 3) / 4 * 4
        val data = row * px
        val out = java.nio.ByteBuffer.allocate(54 + data).order(java.nio.ByteOrder.LITTLE_ENDIAN)
        out.put('B'.code.toByte()).put('M'.code.toByte()).putInt(54 + data).putInt(0).putInt(54)
        out.putInt(40).putInt(px).putInt(px).putShort(1).putShort(24).putInt(0).putInt(data).putInt(2835).putInt(2835).putInt(0).putInt(0)
        val line = ByteArray(row)
        for (y in px - 1 downTo 0) {                       // rows go bottom to top
            for (x in 0 until px) {
                val c = pixels[y * px + x]
                line[x * 3] = c.toByte(); line[x * 3 + 1] = (c shr 8).toByte(); line[x * 3 + 2] = (c shr 16).toByte()   // blue, green, red
            }
            out.put(line)
        }
        return out.array()
    }
}
