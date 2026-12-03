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
import kotlin.math.pow
import kotlin.math.sin
import kotlin.math.sqrt

/*
 * Start-desktop animation: "roll-out".
 *
 * A small cube drops onto a floor grid and rolls, edge over edge, along a path. Every cell it leaves keeps a tile,
 * and the tiles trace the terminal prompt ">_" (the Box mark). When the roll ends the camera swings round to face
 * the prompt, the tiles on the corners of the ">" rise out of the floor one after another into solid blocks while the
 * tiles in between sink away, the roller stays where it stopped and blinks as the block cursor, and finally the
 * camera zooms through the screen into the desktop.
 *
 * Everything is real 3D (orthographic projection) drawn with the painter's algorithm; the roller is rotated
 * with exact 90-degree matrices so its corners land on the grid after every roll.
 */

private val Night = Color(0xFF0E1A1A)
private val Mint = Color(0xFFA8F0DC)
private val Teal = Color(0xFF19A58B)
private val Deep = Color(0xFF0B4F4A)

private const val DURATION_MS = 3800

// Timeline, as fractions of DURATION_MS.
private const val T_ROLL0 = 0.08f   // the drop-in ends and the rolling starts
private const val T_ROLL1 = 0.50f   // the last roll ends
private const val T_RISE0 = 0.50f   // tiles start to rise, the camera starts to swing
private const val T_RISE1 = 0.76f   // the swing is done
private const val T_ZOOM0 = 0.84f   // zoom through the screen

private const val HALF = 0.47f      // half the width of a tile (cells are 1 apart, so there is a thin seam)
private const val SLAB = 0.12f      // height of a freshly laid tile
private const val TALL = 0.80f      // height of a ">" block
private const val LOW = 0.24f       // height of an "_" block

/** The cells (column, row) the roller visits, one roll between neighbours. */
private val PATH = listOf(
    0 to 0, 1 to 0, 1 to 1, 2 to 1, 2 to 2, 2 to 3, 1 to 3, 1 to 4, 0 to 4,   // the ">" (indexes 0..8)
    0 to 5, 1 to 5, 2 to 5, 3 to 5,                                           // travel along the bottom edge
    3 to 4, 4 to 4, 5 to 4,                                                   // the "_" (13, 14), then the cursor (15)
)
private val ROLLS = PATH.size - 1

/** Path indexes whose cell keeps a tile, in the order they are laid. */
private val INK = listOf(0, 1, 2, 3, 4, 5, 6, 7, 8, 13, 14)
private const val CHEVRON_TILES = 9

// ---------------------------------------------------------------------------------------------- small maths

private fun clamp01(x: Float) = x.coerceIn(0f, 1f)
private fun easeOutBack(x: Float): Float { val c1 = 1.70158f; val t = x - 1f; return 1f + (c1 + 1f) * t * t * t + c1 * t * t }
private fun easeInOut(x: Float): Float = if (x < 0.5f) 4f * x * x * x else 1f - (-2f * x + 2f).pow(3) / 2f
private fun easeIn(x: Float) = x * x * x
private fun smooth(x: Float) = x * x * (3f - 2f * x)

private fun bounce(x: Float): Float {
    val n1 = 7.5625f
    val d1 = 2.75f
    return when {
        x < 1f / d1 -> n1 * x * x
        x < 2f / d1 -> { val t = x - 1.5f / d1; n1 * t * t + 0.75f }
        x < 2.5f / d1 -> { val t = x - 2.25f / d1; n1 * t * t + 0.9375f }
        else -> { val t = x - 2.625f / d1; n1 * t * t + 0.984375f }
    }
}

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

/** How the roller is turned after [k] rolls. Rolling towards d = (dx, 0, dz) is a quarter turn around up x d. */
private val ORIENT: List<FloatArray> = run {
    val out = ArrayList<FloatArray>()
    var m = floatArrayOf(1f, 0f, 0f, 0f, 1f, 0f, 0f, 0f, 1f)
    out.add(m)
    for (k in 0 until ROLLS) {
        val dx = (PATH[k + 1].first - PATH[k].first).toFloat()
        val dz = (PATH[k + 1].second - PATH[k].second).toFloat()
        m = mul(rotAbout(dz, 0f, -dx, 0f, 1f), m)
        out.add(m)
    }
    out
}

// ---------------------------------------------------------------------------------------------- camera

/** Orthographic camera: turn by [yaw] around the vertical axis, tilt down by [pitch], look at the floor point (fx, fz). */
private class Cam(val yaw: Float, val pitch: Float, val s: Float, val cx: Float, val cy: Float, val fx: Float, val fz: Float) {
    private val cp = cos(pitch)
    private val sp = sin(pitch)
    private val cw = cos(yaw)
    private val sw = sin(yaw)

    fun pt(x: Float, y: Float, z: Float): Offset {
        val x0 = x - fx
        val z0 = z - fz
        val x1 = x0 * cw + z0 * sw
        val z1 = -x0 * sw + z0 * cw
        return Offset(cx + x1 * s, cy - (y * cp - z1 * sp) * s)
    }

    /** Bigger is nearer to the viewer. */
    fun depth(x: Float, y: Float, z: Float): Float {
        val x0 = x - fx
        val z0 = z - fz
        val z1 = -x0 * sw + z0 * cw
        return y * sp + z1 * cp
    }

    /** A direction in camera space: (right, up, towards the viewer). */
    fun dir(nx: Float, ny: Float, nz: Float): FloatArray {
        val x1 = nx * cw + nz * sw
        val z1 = -nx * sw + nz * cw
        return floatArrayOf(x1, ny * cp - z1 * sp, ny * sp + z1 * cp)
    }
}

// ---------------------------------------------------------------------------------------------- drawing

/** The eight corners of a cube/box: bit 0 is x, bit 1 is y, bit 2 is z (set = the larger side). */
private val FACE_IDX = arrayOf(
    intArrayOf(2, 3, 7, 6),  // up
    intArrayOf(0, 1, 5, 4),  // down
    intArrayOf(1, 3, 7, 5),  // +x
    intArrayOf(0, 2, 6, 4),  // -x
    intArrayOf(4, 5, 7, 6),  // +z
    intArrayOf(0, 1, 3, 2),  // -z
)

private val FLAT_MINT = List(6) { Mint }
private val FLAT_TEAL = List(6) { Teal }
private val ROLLER_TINTS = listOf(Mint, Teal, Teal, Mint, Teal, Mint)

private class Item(val key: Float, val corners: Array<FloatArray>, val tints: List<Color>, val marker: Color?, val bright: Float)

private fun boxCorners(cx: Float, cz: Float, h: Float): Array<FloatArray> = Array(8) { i ->
    floatArrayOf(
        if ((i and 1) != 0) cx + HALF else cx - HALF,
        if ((i and 2) != 0) h else 0f,
        if ((i and 4) != 0) cz + HALF else cz - HALF,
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

/** Draws the faces of a cube/box that point at the viewer, lit from above and the left. */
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
        val lum = (0.42f + 0.58f * (1.1f * ny - 0.45f * n[0] + 0.2f * nz).coerceIn(0f, 1f)) * it.bright
        val q0 = cam.pt(c[idx[0]][0], c[idx[0]][1], c[idx[0]][2])
        val q1 = cam.pt(c[idx[1]][0], c[idx[1]][1], c[idx[1]][2])
        val q2 = cam.pt(c[idx[2]][0], c[idx[2]][1], c[idx[2]][2])
        val q3 = cam.pt(c[idx[3]][0], c[idx[3]][1], c[idx[3]][2])
        fillQuad(q0, q1, q2, q3, shade(it.tints[fi], lum, alpha))
        if (it.marker != null && fi == 0) {
            // A small inset square on the roller's first face, so its turning can be followed.
            val mid = (q0 + q1 + q2 + q3) / 4f
            fillQuad(
                q0 + (mid - q0) * 0.45f, q1 + (mid - q1) * 0.45f, q2 + (mid - q2) * 0.45f, q3 + (mid - q3) * 0.45f,
                shade(it.marker, lum, alpha),
            )
        }
    }
}

/** The roller after [k] finished rolls plus a turn of [theta] around the edge it is tipping over, lifted by [lift]. */
private fun rollerCorners(k: Int, theta: Float, lift: Float): Array<FloatArray> {
    val m = ORIENT[k]
    val ci = PATH[k].first.toFloat()
    val cj = PATH[k].second.toFloat()
    var rot: FloatArray? = null
    var px = 0f
    var pz = 0f
    if (theta > 0f && k < ROLLS) {
        val dx = (PATH[k + 1].first - PATH[k].first).toFloat()
        val dz = (PATH[k + 1].second - PATH[k].second).toFloat()
        rot = rotAbout(dz, 0f, -dx, cos(theta), sin(theta))
        px = ci + dx * 0.5f
        pz = cj + dz * 0.5f
    }
    return Array(8) { i ->
        val w = apply(
            m,
            if ((i and 1) != 0) 0.5f else -0.5f,
            if ((i and 2) != 0) 0.5f else -0.5f,
            if ((i and 4) != 0) 0.5f else -0.5f,
        )
        var x = w[0] + ci
        var y = w[1] + 0.5f
        var z = w[2] + cj
        if (rot != null) {
            val r = apply(rot, x - px, y, z - pz)
            x = px + r[0]; y = r[1]; z = pz + r[2]
        }
        floatArrayOf(x, y + lift, z)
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
            val swing = easeInOut(clamp01((time - T_RISE0) / (T_RISE1 - T_RISE0)))
            val zoom = clamp01((time - T_ZOOM0) / (1f - T_ZOOM0))
            val fade = 1f - clamp01((zoom - 0.3f) / 0.7f)
            val base = min(size.width, size.height) * 0.092f * (1f + 0.10f * swing)
            val cam = Cam(
                yaw = 0.62f + (0.12f - 0.62f) * swing,
                pitch = 0.62f + (0.95f - 0.62f) * swing,
                s = base * (1f + 3f * easeIn(zoom)),
                cx = size.width / 2f, cy = size.height * 0.46f,
                fx = 2.5f, fz = 2.5f,
            )

            // The floor: a faint grid the roller rolls on.
            for (i in 0..5) for (j in 0..5) {
                fillQuad(
                    cam.pt(i - HALF, 0f, j - HALF), cam.pt(i + HALF, 0f, j - HALF),
                    cam.pt(i + HALF, 0f, j + HALF), cam.pt(i - HALF, 0f, j + HALF),
                    Teal.copy(alpha = 0.10f * fade),
                )
            }

            // Where the roller is: how many rolls are done, how far into the next one, how high above the floor.
            val rolling = (time - T_ROLL0) / (T_ROLL1 - T_ROLL0) * ROLLS
            val k: Int
            var theta = 0f
            var lift = 0f
            if (time < T_ROLL0) {
                k = 0
                lift = 4f * (1f - bounce(clamp01(time / T_ROLL0)))
            } else if (rolling >= ROLLS) {
                k = ROLLS
            } else {
                k = rolling.toInt()
                theta = (PI / 2).toFloat() * smooth(rolling - k)
            }
            val roller = rollerCorners(k, theta, lift)

            // Its shadow on the floor, fading as it is lifted.
            var rx = 0f
            var rz = 0f
            for (p in roller) { rx += p[0]; rz += p[2] }
            rx /= 8f; rz /= 8f
            val shadow = 0.34f * fade * (1f - clamp01(lift / 4f))
            fillQuad(
                cam.pt(rx - 0.5f, 0.004f, rz - 0.5f), cam.pt(rx + 0.5f, 0.004f, rz - 0.5f),
                cam.pt(rx + 0.5f, 0.004f, rz + 0.5f), cam.pt(rx - 0.5f, 0.004f, rz + 0.5f),
                Color.Black.copy(alpha = shadow),
            )

            // The tiles laid behind the roller, rising into blocks after the roll.
            val items = ArrayList<Item>()
            INK.forEachIndexed { rank, pathIndex ->
                val born = T_ROLL0 + (pathIndex + 0.5f) * rollDur
                val slab = SLAB * easeOutBack(clamp01((time - born) / 0.04f))
                if (slab > 0.001f) {
                    val chevron = rank < CHEVRON_TILES
                    val keeper = !chevron || pathIndex % 2 == 0   // the corners of the ">" and the "_" stay
                    val cx = PATH[pathIndex].first.toFloat()
                    val cz = PATH[pathIndex].second.toFloat()
                    val h = if (keeper) {
                        val rise = easeOutBack(clamp01((time - T_RISE0 - rank * 0.014f) / 0.09f))
                        slab + ((if (chevron) TALL else LOW) - SLAB) * rise
                    } else {
                        slab * (1f - smooth(clamp01((time - T_RISE0 - rank * 0.014f) / 0.08f)))
                    }
                    if (h > 0.001f) {
                        items.add(Item(cam.depth(cx, 0f, cz), boxCorners(cx, cz, h), if (chevron) FLAT_MINT else FLAT_TEAL, null, 1f))
                    }
                }
            }
            // After the swing the roller blinks like a block cursor.
            val blinkOn = time < T_RISE1 || ((time * DURATION_MS / 380f).toInt() % 2 == 0)
            items.add(Item(cam.depth(rx, 0f, rz) + 0.001f, roller, ROLLER_TINTS, Deep, if (blinkOn) 1f else 0.55f))

            items.sortedBy { it.key }.forEach { drawSolid(cam, it, fade) }
        }
        Text(
            "Box", color = Color(0xFFE9F5F1), fontSize = 34.sp, fontWeight = FontWeight.Bold,
            modifier = Modifier.align(Alignment.BottomCenter).padding(bottom = 120.dp)
                .graphicsLayer { alpha = clamp01((t.value - 0.56f) / 0.12f) * (1f - clamp01((t.value - 0.84f) / 0.12f)) },
        )
        Text(
            "Starting desktop", color = Mint, fontSize = 14.sp, fontFamily = FontFamily.Monospace,
            modifier = Modifier.align(Alignment.BottomCenter).padding(bottom = 88.dp)
                .graphicsLayer { alpha = clamp01((t.value - 0.60f) / 0.12f) * (1f - clamp01((t.value - 0.84f) / 0.12f)) },
        )
    }
}
