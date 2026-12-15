package dev.box

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxScope
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.runtime.withFrameNanos
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.FilterQuality
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.layout.onGloballyPositioned
import androidx.compose.ui.layout.positionOnScreen
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.dp

/**
 * Step 1 of the start-up: the device's logo comes up on black, and a thin bar fills over the window in which Setup can be asked for.
 * Then the desktop starts behind [SplashView], which draws the logo in the very same place (see [Splash.Geometry]), so the picture
 * does not change at the hand-over. Press F2 or hold both volume keys for Setup (handled by the activity); a long press also opens it.
 * [info] is the start-up report; it is given how visible it is, and is gone by the end.
 */
@Composable
fun BootSequence(onDone: () -> Unit, onSetup: () -> Unit, modifier: Modifier = Modifier, info: @Composable BoxScope.(Float) -> Unit) {
    val ctx = LocalContext.current
    val g = remember { Splash.geometry(ctx) }
    val logo = remember { XiaomiLogo.render(g.logoFb) }
    var t by remember { mutableFloatStateOf(0f) }                       // milliseconds since the first frame
    var origin by remember { mutableStateOf(Offset.Zero) }              // this view's corner on the screen (the status bar may sit above it)
    LaunchedEffect(Unit) {
        val t0 = withFrameNanos { it }
        while (t < END) withFrameNanos { t = (it - t0) / 1_000_000f }
        onDone()
    }
    Box(modifier
        .onGloballyPositioned { origin = it.positionOnScreen() }
        .pointerInput(Unit) { detectTapGestures(onLongPress = { onSetup() }) }) {
        Canvas(Modifier.fillMaxSize()) {
            drawRect(Color.Black)
            val fade = ease(((t - LOGO_AT) / LOGO_FADE).coerceIn(0f, 1f))
            val r = g.logoRect()
            val side = IntSize(r.width().toInt(), r.height().toInt())
            drawImage(logo, dstOffset = IntOffset((r.left - origin.x).toInt(), (r.top - origin.y).toInt()), dstSize = side, alpha = fade, filterQuality = FilterQuality.Low)
            // The bar, under the logo where Plymouth's spinner will be; it goes as the report does.
            val out = 1f - ((t - (END - 220f)) / 220f).coerceIn(0f, 1f)
            val w = side.width * 1.2f
            val h = 2.dp.toPx()
            val x = r.centerX() - origin.x - w / 2
            val y = r.bottom - origin.y + 40.dp.toPx()
            drawRect(Color.White.copy(alpha = 0.18f * fade * out), Offset(x, y), Size(w, h))
            drawRect(Color.White.copy(alpha = 0.9f * fade * out), Offset(x, y), Size(w * ((t - BAR_AT) / BAR_MS).coerceIn(0f, 1f), h))
        }
        info(1f - ((t - (END - 220f)) / 220f).coerceIn(0f, 1f))
    }
}

private const val LOGO_AT = 100f
private const val LOGO_FADE = 420f
private const val BAR_AT = 100f
/** How long Setup can be asked for. */
private const val BAR_MS = 1300f
private const val END = BAR_AT + BAR_MS
private fun ease(x: Float) = 1f - (1f - x) * (1f - x) * (1f - x)
