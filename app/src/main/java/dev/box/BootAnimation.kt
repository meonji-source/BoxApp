package dev.box

import androidx.compose.animation.core.Animatable
import androidx.compose.animation.core.LinearEasing
import androidx.compose.animation.core.tween
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.StrokeJoin
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import kotlin.math.PI
import kotlin.math.cos
import kotlin.math.min
import kotlin.math.pow
import kotlin.math.sin

/*
 * Start-desktop animation. The six faces of the Box cube slide in from outside along their normals and snap
 * together with a small overshoot, the cube settles and draws its ">_" prompt, spins once, then zooms through
 * the screen into the desktop. The cube is real 3D (orthographic, isometric camera), so the prompt turns
 * with its face during the spin.
 */

private val Night = Color(0xFF0E1A1A)
private val NightFace = Color(0xFF12302C)
private val Mint = Color(0xFFA8F0DC)
private val Teal = Color(0xFF19A58B)
private val Deep = Color(0xFF0B4F4A)

private const val DURATION_MS = 2800
private const val PITCH = 0.6155f   // 35.264 degrees: the isometric view

/** A square face: corner [o], edge vectors [u] and [v] (v points down on side faces), outward normal [n]. */
private class Face(val o: FloatArray, val u: FloatArray, val v: FloatArray, val n: FloatArray, val color: Color, val delay: Float, val prompt: Boolean = false)

private val FACES = listOf(
    Face(floatArrayOf(-1f, 1f, -1f), floatArrayOf(2f, 0f, 0f), floatArrayOf(0f, 0f, 2f), floatArrayOf(0f, 1f, 0f), Mint, 0f),
    Face(floatArrayOf(-1f, 1f, -1f), floatArrayOf(0f, 0f, 2f), floatArrayOf(0f, -2f, 0f), floatArrayOf(-1f, 0f, 0f), Deep, 0.15f, prompt = true),
    Face(floatArrayOf(-1f, 1f, 1f), floatArrayOf(2f, 0f, 0f), floatArrayOf(0f, -2f, 0f), floatArrayOf(0f, 0f, 1f), Teal, 0.30f),
    Face(floatArrayOf(1f, 1f, 1f), floatArrayOf(0f, 0f, -2f), floatArrayOf(0f, -2f, 0f), floatArrayOf(1f, 0f, 0f), Deep, 0.40f),
    Face(floatArrayOf(1f, 1f, -1f), floatArrayOf(-2f, 0f, 0f), floatArrayOf(0f, -2f, 0f), floatArrayOf(0f, 0f, -1f), Teal, 0.40f),
    Face(floatArrayOf(-1f, -1f, 1f), floatArrayOf(2f, 0f, 0f), floatArrayOf(0f, 0f, -2f), floatArrayOf(0f, -1f, 0f), NightFace, 0.45f),
)

/** The camera: turn by [yaw] around the vertical axis, tilt down by [PITCH], project without perspective. */
private class Cam(val yaw: Float, val s: Float, val cx: Float, val cy: Float, val squash: Float) {
    private val cp = cos(PITCH)
    private val sp = sin(PITCH)
    private val cw = cos(yaw)
    private val sw = sin(yaw)

    fun rot(x: Float, y: Float, z: Float): FloatArray {
        val x1 = x * cw + z * sw
        val z1 = -x * sw + z * cw
        return floatArrayOf(x1, y * cp - z1 * sp, y * sp + z1 * cp)
    }

    fun pt(x: Float, y: Float, z: Float): Offset {
        val r = rot(x, y, z)
        return Offset(cx + r[0] * s, cy - r[1] * s * squash)
    }
}

private fun clamp01(x: Float) = x.coerceIn(0f, 1f)
private fun easeOutBack(x: Float): Float { val c1 = 1.70158f; val t = x - 1f; return 1f + (c1 + 1f) * t * t * t + c1 * t * t }
private fun easeInOut(x: Float): Float = if (x < 0.5f) 4f * x * x * x else 1f - (-2f * x + 2f).pow(3) / 2f
private fun easeIn(x: Float) = x * x * x

/** The first part [p] (0..1) of a polyline. */
private fun trim(pts: List<Offset>, p: Float): List<Offset> {
    if (p <= 0f) return emptyList()
    if (p >= 1f) return pts
    val pos = p * (pts.size - 1)
    val whole = pos.toInt()
    val a = pts[whole]
    val b = pts[whole + 1]
    val fr = pos - whole
    return ArrayList(pts.subList(0, whole + 1)).apply { add(Offset(a.x + (b.x - a.x) * fr, a.y + (b.y - a.y) * fr)) }
}

private val CHEVRON = listOf(Offset(0.20f, 0.30f), Offset(0.40f, 0.50f), Offset(0.20f, 0.70f))
private val UNDERSCORE = listOf(Offset(0.50f, 0.72f), Offset(0.78f, 0.72f))

private fun DrawScope.drawFace(cam: Cam, f: Face, push: Float, alpha: Float, prompt: Float) {
    fun p(u: Float, v: Float, out: Float = 0f): Offset = cam.pt(
        f.o[0] + f.u[0] * u + f.v[0] * v + f.n[0] * (push + out),
        f.o[1] + f.u[1] * u + f.v[1] * v + f.n[1] * (push + out),
        f.o[2] + f.u[2] * u + f.v[2] * v + f.n[2] * (push + out),
    )
    val quad = Path().apply {
        val a = p(0f, 0f); moveTo(a.x, a.y)
        val b = p(1f, 0f); lineTo(b.x, b.y)
        val c = p(1f, 1f); lineTo(c.x, c.y)
        val d = p(0f, 1f); lineTo(d.x, d.y)
        close()
    }
    drawPath(quad, f.color.copy(alpha = alpha))
    if (f.prompt && prompt > 0f) {
        val stroke = Stroke(width = cam.s * 0.16f, cap = StrokeCap.Round, join = StrokeJoin.Round)
        fun line(pts: List<Offset>) {
            if (pts.size < 2) return
            val path = Path()
            pts.forEachIndexed { i, q -> val o = p(q.x, q.y, 0.01f); if (i == 0) path.moveTo(o.x, o.y) else path.lineTo(o.x, o.y) }
            drawPath(path, Mint.copy(alpha = alpha), style = stroke)
        }
        line(trim(CHEVRON, clamp01(prompt / 0.6f)))
        line(trim(UNDERSCORE, clamp01((prompt - 0.6f) / 0.4f)))
    }
}

@Composable
fun BootAnimation(onDone: () -> Unit, modifier: Modifier = Modifier) {
    val t = remember { Animatable(0f) }
    var finished by remember { mutableStateOf(false) }
    fun finish() { if (!finished) { finished = true; onDone() } }
    LaunchedEffect(Unit) {
        t.animateTo(1f, tween(DURATION_MS, easing = LinearEasing))
        finish()
    }
    Box(
        modifier.background(Night).clickable(interactionSource = remember { MutableInteractionSource() }, indication = null) { finish() },
    ) {
        Canvas(Modifier.fillMaxSize()) {
            val time = t.value
            val assemble = time / 0.40f
            val settle = clamp01((time - 0.40f) / 0.14f)
            val spin = clamp01((time - 0.54f) / 0.28f)
            val zoom = clamp01((time - 0.82f) / 0.18f)
            val fade = 1f - clamp01((zoom - 0.3f) / 0.7f)
            val yaw = (PI / 4).toFloat() + (2 * PI).toFloat() * easeInOut(spin)
            val squash = 1f - 0.07f * sin(PI.toFloat() * settle)
            val base = min(size.width, size.height) * 0.17f
            val cam = Cam(yaw, base * (1f + 3f * easeIn(zoom)), size.width / 2f, size.height * 0.45f, squash)

            // Soft shadow under the cube, growing as it assembles.
            val shadowW = base * 2.6f * clamp01(assemble)
            drawOval(Color.Black.copy(alpha = 0.30f * clamp01(assemble) * fade),
                topLeft = Offset(size.width / 2f - shadowW / 2f, size.height * 0.45f + base * 1.9f), size = Size(shadowW, base * 0.5f))

            FACES.map { it to cam.rot(it.n[0], it.n[1], it.n[2])[2] }
                .filter { it.second > 0.001f }
                .sortedBy { it.second }
                .forEach { (f, _) ->
                    val local = clamp01((assemble - f.delay) / 0.55f)
                    drawFace(cam, f, 2.4f * (1f - easeOutBack(local)), clamp01(local * 3f) * fade, clamp01((time - 0.42f) / 0.12f))
                }
        }
        Text(
            "Box", color = Color(0xFFE9F5F1), fontSize = 34.sp, fontWeight = FontWeight.Bold,
            modifier = Modifier.align(Alignment.BottomCenter).padding(bottom = 120.dp)
                .graphicsLayer { alpha = clamp01((t.value - 0.50f) / 0.12f) * (1f - clamp01((t.value - 0.82f) / 0.12f)) },
        )
        Text(
            "Starting desktop", color = Mint, fontSize = 14.sp, fontFamily = FontFamily.Monospace,
            modifier = Modifier.align(Alignment.BottomCenter).padding(bottom = 88.dp)
                .graphicsLayer { alpha = clamp01((t.value - 0.56f) / 0.12f) * (1f - clamp01((t.value - 0.82f) / 0.12f)) },
        )
    }
}
