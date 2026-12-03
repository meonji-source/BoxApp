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
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import kotlin.math.PI
import kotlin.math.cos
import kotlin.math.min
import kotlin.math.abs
import kotlin.math.pow
import kotlin.math.sin
import kotlin.math.sqrt

/*
 * Start-desktop animation: "tumble".
 *
 * A small bright cube pops in and tumbles, edge over edge, around the outline of a big cube seen in isometric view,
 * along all three axes (across the top, down the side, along the bottom, up the other side). Every cell it leaves
 * keeps a cube, so a ring of little cubes with one gap is left behind. The roller closes the gap and keeps going
 * into the middle. Then the three visible faces fill in with little cubes, spreading out from the ring, the seams
 * between them close until it is one solid Box, the Box turns a face square to the viewer, and the camera pushes
 * through that face, as if into a screen, into the desktop.
 *
 * Everything is real 3D (orthographic projection) drawn with the painter's algorithm; the roller is turned with
 * exact quarter-turn matrices so its corners land on the grid after every roll.
 */

private val Night = Color(0xFF0E1A1A)
private val Mint = Color(0xFFA8F0DC)
private val Teal = Color(0xFF19A58B)
private val Deep = Color(0xFF0B4F4A)
private val Glow = Color(0xFFE9F5F1)

private const val DURATION_MS = 5300

// Timeline, as fractions of DURATION_MS (written as milliseconds).
private const val T_ROLL0 = 300f / DURATION_MS    // the roller has popped in and starts to roll
private const val T_ROLL1 = 2600f / DURATION_MS   // the last roll ends
private const val T_FILL0 = 2600f / DURATION_MS   // the faces start to fill in
private const val T_FILL1 = 3550f / DURATION_MS   // the isometric camera has settled
private const val T_FUSE0 = 3450f / DURATION_MS   // the seams between the cubes close, the roller melts into the Box
private const val T_FUSE1 = 3950f / DURATION_MS
private const val T_TURN0 = 3900f / DURATION_MS   // the Box turns a face to the viewer
private const val T_TURN1 = 4500f / DURATION_MS
private const val T_ZOOM0 = 4500f / DURATION_MS   // push through that face into the desktop

private const val N = 4             // the big cube is N x N x N little cubes
private const val HALF = 0.47f      // half the width of a little cube (cells are 1 apart, so there is a thin seam)

/** The cells (x, y, z) the roller visits, one roll between neighbours: round the outline of the cube, then into the middle. */
private val PATH: List<IntArray> = run {
    val out = ArrayList<IntArray>()
    var x = N - 1
    var y = N - 1
    var z = 0
    out.add(intArrayOf(x, y, z))
    fun go(dx: Int, dy: Int, dz: Int) {
        repeat(N - 1) { x += dx; y += dy; z += dz; out.add(intArrayOf(x, y, z)) }
    }
    go(-1, 0, 0); go(0, 0, 1); go(0, -1, 0); go(1, 0, 0); go(0, 0, -1); go(0, 1, 0)   // the hexagon, back to the start cell
    go(0, 0, 1)                                                                       // on to the near corner
    out
}
private val ROLLS = PATH.size - 1

/** The cells of the three visible faces that the roller did not visit, nearest to its path first. */
private val SHELL: List<IntArray> = run {
    val onPath = PATH.map { listOf(it[0], it[1], it[2]) }.toSet()
    val cells = ArrayList<IntArray>()
    for (x in 0 until N) for (y in 0 until N) for (z in 0 until N) {
        if ((x == N - 1 || y == N - 1 || z == N - 1) && listOf(x, y, z) !in onPath) cells.add(intArrayOf(x, y, z))
    }
    cells.sortedBy { c -> PATH.minOf { abs(it[0] - c[0]) + abs(it[1] - c[1]) + abs(it[2] - c[2]) } }
}

// ---------------------------------------------------------------------------------------------- small maths

private fun clamp01(x: Float) = x.coerceIn(0f, 1f)
private fun easeOutBack(x: Float): Float { val c1 = 1.70158f; val t = x - 1f; return 1f + (c1 + 1f) * t * t * t + c1 * t * t }
private fun easeInOut(x: Float): Float = if (x < 0.5f) 4f * x * x * x else 1f - (-2f * x + 2f).pow(3) / 2f
private fun easeIn(x: Float) = x * x * x
private fun smooth(x: Float) = x * x * (3f - 2f * x)
private fun mix(a: Color, b: Color, t: Float) =
    Color(a.red + (b.red - a.red) * t, a.green + (b.green - a.green) * t, a.blue + (b.blue - a.blue) * t, 1f)

/** The colour of a Box face by the way it points: bright on top, deep on the +x side, teal on the others. */
private fun boxTint(nx: Float, ny: Float) = if (ny > 0.5f) Mint else if (nx > 0.5f) Deep else Teal

/** Row-major 3x3 matrix turning by an angle (given as [c] = cos, [s] = sin) around the unit axis (ax, ay, az). */
private fun rotAbout(ax: Float, ay: Float, az: Float, c: Float, s: Float): FloatArray {
    val k = 1f - c
    return floatArrayOf(
        c + ax * ax * k, ax * ay * k - az * s, ax * az * k + ay * s,
        ay * ax * k + az * s, c + ay * ay * k, ay * az * k - ax * s,
        az * ax * k - ay * s, az * ay * k + ax * s, c + az * az * k,
    )
}

private fun mul(a: FloatArray, b: FloatArray): FloatArray = FloatArray(9) { i ->
    val r = i / 3
    val c = i % 3
    a[r * 3] * b[c] + a[r * 3 + 1] * b[3 + c] + a[r * 3 + 2] * b[6 + c]
}

private fun apply(m: FloatArray, x: Float, y: Float, z: Float) = floatArrayOf(
    m[0] * x + m[1] * y + m[2] * z,
    m[3] * x + m[4] * y + m[5] * z,
    m[6] * x + m[7] * y + m[8] * z,
)

/** The direction of roll number [k]. */
private fun dirOf(k: Int) = intArrayOf(PATH[k + 1][0] - PATH[k][0], PATH[k + 1][1] - PATH[k][1], PATH[k + 1][2] - PATH[k][2])

/** The side the roller bulges out to while it tips over (up for sideways rolls, towards the viewer for vertical ones). */
private fun bulgeOf(d: IntArray) = if (d[1] != 0) intArrayOf(0, 0, 1) else intArrayOf(0, 1, 0)

/** The axis of a roll in direction [d]: bulge x direction. */
private fun axisOf(d: IntArray): FloatArray {
    val n = bulgeOf(d)
    return floatArrayOf(
        (n[1] * d[2] - n[2] * d[1]).toFloat(),
        (n[2] * d[0] - n[0] * d[2]).toFloat(),
        (n[0] * d[1] - n[1] * d[0]).toFloat(),
    )
}

/** How the roller is turned after [k] rolls. */
private val ORIENT: List<FloatArray> = run {
    val out = ArrayList<FloatArray>()
    var m = floatArrayOf(1f, 0f, 0f, 0f, 1f, 0f, 0f, 0f, 1f)
    out.add(m)
    for (k in 0 until ROLLS) {
        val a = axisOf(dirOf(k))
        m = mul(rotAbout(a[0], a[1], a[2], 0f, 1f), m)
        out.add(m)
    }
    out
}

// ---------------------------------------------------------------------------------------------- camera

/** Orthographic camera: turn by [yaw] around the vertical axis, tilt down by [pitch], look at the point (f, f, f). */
private class Cam(val yaw: Float, val pitch: Float, val s: Float, val cx: Float, val cy: Float, val f: Float) {
    private val cp = cos(pitch)
    private val sp = sin(pitch)
    private val cw = cos(yaw)
    private val sw = sin(yaw)

    fun pt(x: Float, y: Float, z: Float): Offset {
        val x0 = x - f
        val z0 = z - f
        val x1 = x0 * cw + z0 * sw
        val z1 = -x0 * sw + z0 * cw
        return Offset(cx + x1 * s, cy - ((y - f) * cp - z1 * sp) * s)
    }

    /** Bigger is nearer to the viewer. */
    fun depth(x: Float, y: Float, z: Float): Float {
        val x0 = x - f
        val z0 = z - f
        val z1 = -x0 * sw + z0 * cw
        return (y - f) * sp + z1 * cp
    }

    /** A direction in camera space: (right, up, towards the viewer). */
    fun dir(nx: Float, ny: Float, nz: Float): FloatArray {
        val x1 = nx * cw + nz * sw
        val z1 = -nx * sw + nz * cw
        return floatArrayOf(x1, ny * cp - z1 * sp, ny * sp + z1 * cp)
    }
}

// ---------------------------------------------------------------------------------------------- drawing

/** The eight corners of a cube: bit 0 is x, bit 1 is y, bit 2 is z (set = the larger side). Faces by corner index. */
private val FACE_IDX = arrayOf(
    intArrayOf(2, 3, 7, 6),  // up
    intArrayOf(0, 1, 5, 4),  // down
    intArrayOf(1, 3, 7, 5),  // +x
    intArrayOf(0, 2, 6, 4),  // -x
    intArrayOf(4, 5, 7, 6),  // +z
    intArrayOf(0, 1, 3, 2),  // -z
)

/** The colours of the Box: bright on top, teal on the left face (+z), deep on the right face (+x). In FACE_IDX order. */
private val BOX_TINTS = listOf(Mint, Mint, Deep, Deep, Teal, Teal)
private val ROLLER_TINTS = List(6) { Glow }

/** [blend] is how far the cube has become part of the Box: 0 = the lit roller with its own colours, 1 = a Box cube. */
private class Item(val key: Float, val corners: Array<FloatArray>, val tints: List<Color>, val marker: Color?, val blend: Float)

private fun cubeCorners(c: IntArray, half: Float): Array<FloatArray> = Array(8) { i ->
    floatArrayOf(
        c[0] + if ((i and 1) != 0) half else -half,
        c[1] + if ((i and 2) != 0) half else -half,
        c[2] + if ((i and 4) != 0) half else -half,
    )
}

private fun shade(c: Color, f: Float, a: Float) =
    Color((c.red * f).coerceIn(0f, 1f), (c.green * f).coerceIn(0f, 1f), (c.blue * f).coerceIn(0f, 1f), a.coerceIn(0f, 1f))

private fun DrawScope.fillQuad(a: Offset, b: Offset, c: Offset, d: Offset, color: Color) {
    val p = Path()
    p.moveTo(a.x, a.y)
    p.lineTo(b.x, b.y)
    p.lineTo(c.x, c.y)
    p.lineTo(d.x, d.y)
    p.close()
    drawPath(p, color)
}

/** Draws the faces of a cube that point at the viewer: one flat colour per face once [Item.blend] is 1, lit before. */
private fun DrawScope.drawSolid(cam: Cam, it: Item, alpha: Float) {
    val c = it.corners
    var mx = 0f
    var my = 0f
    var mz = 0f
    for (p in c) { mx += p[0]; my += p[1]; mz += p[2] }
    mx /= 8f; my /= 8f; mz /= 8f
    for (fi in FACE_IDX.indices) {
        val idx = FACE_IDX[fi]
        val a = c[idx[0]]
        val b = c[idx[1]]
        val d = c[idx[3]]
        var nx = (b[1] - a[1]) * (d[2] - a[2]) - (b[2] - a[2]) * (d[1] - a[1])
        var ny = (b[2] - a[2]) * (d[0] - a[0]) - (b[0] - a[0]) * (d[2] - a[2])
        var nz = (b[0] - a[0]) * (d[1] - a[1]) - (b[1] - a[1]) * (d[0] - a[0])
        val ox = (c[idx[0]][0] + c[idx[1]][0] + c[idx[2]][0] + c[idx[3]][0]) / 4f - mx
        val oy = (c[idx[0]][1] + c[idx[1]][1] + c[idx[2]][1] + c[idx[3]][1]) / 4f - my
        val oz = (c[idx[0]][2] + c[idx[1]][2] + c[idx[2]][2] + c[idx[3]][2]) / 4f - mz
        if (nx * ox + ny * oy + nz * oz < 0f) { nx = -nx; ny = -ny; nz = -nz }
        val len = sqrt(nx * nx + ny * ny + nz * nz)
        if (len < 1e-6f) continue
        nx /= len; ny /= len; nz /= len
        val n = cam.dir(nx, ny, nz)
        if (n[2] <= 0.001f) continue
        val lit = 0.62f + 0.38f * (1.1f * ny - 0.45f * n[0] + 0.2f * nz).coerceIn(0f, 1f)
        val lum = lit + (1f - lit) * it.blend
        val target = boxTint(nx, ny)
        val q0 = cam.pt(c[idx[0]][0], c[idx[0]][1], c[idx[0]][2])
        val q1 = cam.pt(c[idx[1]][0], c[idx[1]][1], c[idx[1]][2])
        val q2 = cam.pt(c[idx[2]][0], c[idx[2]][1], c[idx[2]][2])
        val q3 = cam.pt(c[idx[3]][0], c[idx[3]][1], c[idx[3]][2])
        fillQuad(q0, q1, q2, q3, shade(mix(it.tints[fi], target, it.blend), lum, alpha))
        if (it.marker != null && fi == 0 && it.blend < 0.999f) {
            // A small inset square on the roller's first face, so its turning can be followed.
            val mid = (q0 + q1 + q2 + q3) / 4f
            fillQuad(
                q0 + (mid - q0) * 0.45f, q1 + (mid - q1) * 0.45f, q2 + (mid - q2) * 0.45f, q3 + (mid - q3) * 0.45f,
                shade(mix(it.marker, target, it.blend), lum, alpha),
            )
        }
    }
}

/** The roller after [k] finished rolls plus a turn of [theta] around the edge it is tipping over, grown to [scale]. */
private fun rollerCorners(k: Int, theta: Float, scale: Float): Array<FloatArray> {
    val m = ORIENT[k]
    val c = PATH[k]
    var rot: FloatArray? = null
    var px = 0f
    var py = 0f
    var pz = 0f
    if (theta > 0f && k < ROLLS) {
        val d = dirOf(k)
        val n = bulgeOf(d)
        val a = axisOf(d)
        rot = rotAbout(a[0], a[1], a[2], cos(theta), sin(theta))
        // The edge it tips over: the bottom edge on the side it moves to (the bulge side is "up").
        px = c[0] + (d[0] - n[0]) * 0.5f
        py = c[1] + (d[1] - n[1]) * 0.5f
        pz = c[2] + (d[2] - n[2]) * 0.5f
    }
    val h = 0.5f * scale
    return Array(8) { i ->
        val w = apply(m, if ((i and 1) != 0) h else -h, if ((i and 2) != 0) h else -h, if ((i and 4) != 0) h else -h)
        var x = w[0] + c[0]
        var y = w[1] + c[1]
        var z = w[2] + c[2]
        if (rot != null) {
            val r = apply(rot, x - px, y - py, z - pz)
            x = px + r[0]; y = py + r[1]; z = pz + r[2]
        }
        floatArrayOf(x, y, z)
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
            val rollDur = (T_ROLL1 - T_ROLL0) / ROLLS
            val fuse = easeInOut(clamp01((time - T_FUSE0) / (T_FUSE1 - T_FUSE0)))
            val turn = easeInOut(clamp01((time - T_TURN0) / (T_TURN1 - T_TURN0)))
            val zoom = clamp01((time - T_ZOOM0) / (1f - T_ZOOM0))
            val fade = 1f - clamp01((zoom - 0.3f) / 0.7f)
            val cam = Cam(
                // The view settles into the isometric one (pitch 35.264 degrees) while the cube is built, then the
                // Box turns until the +z face looks straight at the viewer.
                yaw = (-(PI / 4).toFloat() - 0.18f * (1f - easeInOut(clamp01(time / T_FILL1)))) * (1f - turn),
                pitch = 0.6155f * (1f - turn),
                s = min(size.width, size.height) * 0.095f * (1f + 5f * easeIn(zoom)),
                cx = size.width / 2f, cy = size.height * 0.47f,
                f = (N - 1) / 2f,
            )
            val half = HALF + 0.03f * fuse
            val items = ArrayList<Item>()

            // The cubes left behind: one for every cell the roller has left (not the one it started from, so the
            // ring has a gap until the roller comes back round to it).
            for (p in 1 until ROLLS) {
                val sc = easeOutBack(clamp01((time - (T_ROLL0 + (p + 0.5f) * rollDur)) / 0.035f))
                if (sc > 0.001f) {
                    val c = PATH[p]
                    items.add(Item(cam.depth(c[0].toFloat(), c[1].toFloat(), c[2].toFloat()), cubeCorners(c, half * sc), BOX_TINTS, null, 1f))
                }
            }
            // The faces filling in, spreading out from the ring.
            SHELL.forEachIndexed { r, c ->
                val sc = easeOutBack(clamp01((time - (T_FILL0 + r.toFloat() / SHELL.size * 0.12f)) / 0.04f))
                if (sc > 0.001f) {
                    items.add(Item(cam.depth(c[0].toFloat(), c[1].toFloat(), c[2].toFloat()), cubeCorners(c, half * sc), BOX_TINTS, null, 1f))
                }
            }

            // The roller: pops in, rolls, and stays in the middle of the finished Box.
            val rolling = (time - T_ROLL0) / (T_ROLL1 - T_ROLL0) * ROLLS
            val k: Int
            var theta = 0f
            var scale = 1f
            if (time < T_ROLL0) {
                k = 0
                scale = easeOutBack(clamp01(time / T_ROLL0))
            } else if (rolling >= ROLLS) {
                k = ROLLS
            } else {
                k = rolling.toInt()
                val f = rolling - k
                theta = (PI / 2).toFloat() * (0.35f * f + 0.65f * smooth(f))
            }
            val roller = rollerCorners(k, theta, scale)
            var rx = 0f
            var ry = 0f
            var rz = 0f
            for (p in roller) { rx += p[0]; ry += p[1]; rz += p[2] }
            // Once the cube is built the roller melts into it, so the Box is one colour per face when it turns.
            val melt = easeInOut(clamp01((time - T_FUSE0) / (T_FUSE1 - T_FUSE0)))
            items.add(Item(cam.depth(rx / 8f, ry / 8f, rz / 8f) + 0.001f, roller, ROLLER_TINTS, Teal, melt))

            items.sortedBy { it.key }.forEach { drawSolid(cam, it, fade) }
        }
        Text(
            "Bux", color = Color(0xFFE9F5F1), fontSize = 34.sp, fontWeight = FontWeight.Bold,
            modifier = Modifier.align(Alignment.BottomCenter).padding(bottom = 120.dp)
                .graphicsLayer { alpha = clamp01((t.value - 0.50f) / 0.10f) * (1f - clamp01((t.value - T_ZOOM0) / 0.08f)) },
        )
        Text(
            "Starting desktop", color = Mint, fontSize = 14.sp, fontFamily = FontFamily.Monospace,
            modifier = Modifier.align(Alignment.BottomCenter).padding(bottom = 88.dp)
                .graphicsLayer { alpha = clamp01((t.value - 0.54f) / 0.10f) * (1f - clamp01((t.value - T_ZOOM0) / 0.08f)) },
        )
    }
}
