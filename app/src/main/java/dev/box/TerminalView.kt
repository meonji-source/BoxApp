package dev.box

import android.graphics.Paint
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.gestures.detectVerticalDragGestures
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.ExperimentalComposeUiApi
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.graphics.drawscope.drawIntoCanvas
import androidx.compose.ui.graphics.nativeCanvas
import androidx.compose.ui.input.key.Key
import androidx.compose.ui.input.key.KeyEvent
import androidx.compose.ui.input.key.KeyEventType
import androidx.compose.ui.input.key.isAltPressed
import androidx.compose.ui.input.key.isCtrlPressed
import androidx.compose.ui.input.key.isShiftPressed
import androidx.compose.ui.input.key.key
import androidx.compose.ui.input.key.onPreviewKeyEvent
import androidx.compose.ui.input.key.type
import androidx.compose.ui.input.key.utf16CodePoint
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.layout.onSizeChanged
import androidx.compose.ui.platform.LocalClipboardManager
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalSoftwareKeyboardController
import androidx.compose.ui.text.AnnotatedString
import androidx.compose.ui.text.TextRange
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.input.TextFieldValue
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import kotlin.math.ceil

private val TermFg = 0xFFA8F0DC.toInt()
private val TermBg = 0xFF0E1A1A.toInt()
private val TermLine = Color(0xFF19A58B)
private val TermMint = Color(0xFFA8F0DC)
private const val ZWSP = "\u200B"

/** Turns a hardware key press into the bytes a terminal expects. */
private fun encode(e: KeyEvent, appCursor: Boolean): String? {
    val alt = e.isAltPressed
    val ctrl = e.isCtrlPressed
    val shift = e.isShiftPressed
    fun arrow(c: Char): String {
        val mod = 1 + (if (shift) 1 else 0) + (if (alt) 2 else 0) + (if (ctrl) 4 else 0)
        return if (mod > 1) "\u001b[1;$mod$c" else if (appCursor) "\u001bO$c" else "\u001b[$c"
    }
    return when (e.key) {
        Key.Enter, Key.NumPadEnter -> "\r"
        Key.Backspace -> "\u007f"
        Key.Tab -> if (shift) "\u001b[Z" else "\t"
        Key.Escape -> "\u001b"
        Key.DirectionUp -> arrow('A')
        Key.DirectionDown -> arrow('B')
        Key.DirectionRight -> arrow('C')
        Key.DirectionLeft -> arrow('D')
        Key.MoveHome -> "\u001b[H"
        Key.MoveEnd -> "\u001b[F"
        Key.PageUp -> "\u001b[5~"
        Key.PageDown -> "\u001b[6~"
        Key.Delete -> "\u001b[3~"
        Key.Insert -> "\u001b[2~"
        Key.F1 -> "\u001bOP"
        Key.F2 -> "\u001bOQ"
        Key.F3 -> "\u001bOR"
        Key.F4 -> "\u001bOS"
        Key.F5 -> "\u001b[15~"
        Key.F6 -> "\u001b[17~"
        Key.F7 -> "\u001b[18~"
        Key.F8 -> "\u001b[19~"
        Key.F9 -> "\u001b[20~"
        Key.F10 -> "\u001b[21~"
        Key.F11 -> "\u001b[23~"
        Key.F12 -> "\u001b[24~"
        else -> {
            val cp = e.utf16CodePoint
            if (cp == 0) null
            else if (ctrl) {
                val u = cp.toChar().uppercaseChar()
                if (u in '@'..'_') (u.code and 0x1F).toChar().toString() else if (cp == ' '.code) "\u0000" else null
            } else {
                val s = String(Character.toChars(cp))
                if (alt) "\u001b$s" else s
            }
        }
    }
}

/**
 * The terminal: the cell grid on a canvas, plus a hidden text field that brings up the on-screen keyboard and
 * collects what is typed on it. Hardware keys are handled directly. [onTab] is called with -1 or +1 for Alt+Left/Right.
 */
@OptIn(ExperimentalComposeUiApi::class)
@Composable
fun TerminalPane(session: TerminalSession, onTab: (Int) -> Unit, modifier: Modifier = Modifier) {
    val ctx = LocalContext.current
    val density = LocalDensity.current
    val clipboard = LocalClipboardManager.current
    val keyboard = LocalSoftwareKeyboardController.current
    val paint = remember {
        Paint(Paint.ANTI_ALIAS_FLAG).apply { typeface = ctx.resources.getFont(R.font.vt323); textSize = with(density) { 21.sp.toPx() } }
    }
    val cellW = remember(paint) { paint.measureText("M") }
    val cellH = remember(paint) { ceil(paint.fontMetrics.descent - paint.fontMetrics.ascent) }
    val baseline = remember(paint) { -paint.fontMetrics.ascent }
    val focus = remember { FocusRequester() }
    var field by remember { mutableStateOf(TextFieldValue(ZWSP, TextRange(1))) }
    var ctrl by remember { mutableStateOf(false) }
    var drag by remember { mutableStateOf(0f) }

    LaunchedEffect(Unit) { session.start(); focus.requestFocus() }

    fun sendTyped(s: String) {
        var out = s.replace("\n", "\r")
        if (ctrl && out.length == 1) {
            val u = out[0].uppercaseChar()
            if (u in '@'..'_') out = (u.code and 0x1F).toChar().toString()
            ctrl = false
        }
        session.send(out)
    }

    Column(modifier) {
        Box(
            Modifier.weight(1f).fillMaxWidth().background(Color(TermBg))
                .onSizeChanged { s -> session.resize((s.width / cellW).toInt().coerceIn(20, 300), (s.height / cellH).toInt().coerceIn(5, 200)) }
                .pointerInput(Unit) { detectTapGestures(onTap = { focus.requestFocus(); keyboard?.show() }) }
                .pointerInput(Unit) {
                    detectVerticalDragGestures { _, dy ->
                        drag += dy
                        val lines = (drag / cellH).toInt()
                        if (lines != 0) { session.scrollBy(lines); drag -= lines * cellH }
                    }
                },
        ) {
            Canvas(Modifier.fillMaxSize()) {
                val version = session.version
                val off = session.scrollOffset
                drawIntoCanvas { canvas ->
                    val nc = canvas.nativeCanvas
                    val fill = Paint()
                    val emu = session.emu
                    synchronized(emu) {
                        val run = StringBuilder()
                        for (r in 0 until emu.rows) {
                            val line = emu.display(r, off)
                            val n = minOf(line.ch.size, emu.cols)
                            val y = r * cellH
                            var runX = 0f; var runFg = 0; var runBold = false
                            fun flush() {
                                if (run.isNotEmpty()) {
                                    paint.color = runFg; paint.isFakeBoldText = runBold
                                    nc.drawText(run, 0, run.length, runX, y + baseline, paint)
                                    run.setLength(0)
                                }
                            }
                            for (c in 0 until n) {
                                val at = line.at[c]
                                var f = if (line.fg[c] == 0) TermFg else line.fg[c]
                                var b = if (line.bg[c] == 0) TermBg else line.bg[c]
                                if (at and TerminalEmulator.INVERSE != 0) { val t = f; f = b; b = t }
                                val x = c * cellW
                                if (b != TermBg) { fill.color = b; nc.drawRect(x, y, x + cellW, y + cellH, fill) }
                                val bold = at and TerminalEmulator.BOLD != 0
                                if (run.isNotEmpty() && (f != runFg || bold != runBold)) flush()
                                if (run.isEmpty()) { runX = x; runFg = f; runBold = bold }
                                run.appendCodePoint(line.ch[c])
                                if (at and TerminalEmulator.UNDER != 0) { fill.color = f; nc.drawRect(x, y + baseline + 2f, x + cellW, y + baseline + 4f, fill) }
                            }
                            flush()
                        }
                        if (off == 0 && emu.cursorVisible && emu.curR < emu.rows) {
                            val x = emu.curC * cellW; val y = emu.curR * cellH
                            fill.color = TermFg; nc.drawRect(x, y, x + cellW, y + cellH, fill)
                            val ch = emu.display(emu.curR, 0).ch[emu.curC.coerceIn(0, emu.cols - 1)]
                            paint.color = TermBg; paint.isFakeBoldText = false
                            nc.drawText(String(Character.toChars(ch)), x, y + baseline, paint)
                        }
                    }
                }
                if (version < 0) return@Canvas
            }
            BasicTextField(
                value = field,
                onValueChange = { nv ->
                    val t = nv.text
                    if (!session.running) { if (t.contains("\n")) session.start() }
                    else if (t.isEmpty()) session.send("\u007f")
                    else { val typed = t.replace(ZWSP, ""); if (typed.isNotEmpty()) sendTyped(typed) }
                    field = TextFieldValue(ZWSP, TextRange(1))
                },
                modifier = Modifier.size(1.dp).alpha(0f).focusRequester(focus).onPreviewKeyEvent { e ->
                    if (e.type != KeyEventType.KeyDown) return@onPreviewKeyEvent false
                    if (e.isAltPressed && e.key == Key.DirectionLeft) { onTab(-1); return@onPreviewKeyEvent true }
                    if (e.isAltPressed && e.key == Key.DirectionRight) { onTab(1); return@onPreviewKeyEvent true }
                    if (!session.running) { if (e.key == Key.Enter) session.start(); return@onPreviewKeyEvent true }
                    if (e.isShiftPressed && e.key == Key.PageUp) { session.scrollBy(session.emu.rows / 2); return@onPreviewKeyEvent true }
                    if (e.isShiftPressed && e.key == Key.PageDown) { session.scrollBy(-session.emu.rows / 2); return@onPreviewKeyEvent true }
                    val s = encode(e, session.emu.appCursor) ?: return@onPreviewKeyEvent false
                    session.send(s)
                    true
                },
                keyboardOptions = KeyboardOptions(autoCorrect = false, keyboardType = KeyboardType.Password),
                textStyle = TextStyle(color = Color.Transparent),
                cursorBrush = SolidColor(Color.Transparent),
            )
        }
        ExtraKeys(
            ctrl = ctrl,
            onCtrl = { ctrl = !ctrl },
            onKey = { k ->
                val app = session.emu.appCursor
                session.send(when (k) {
                    "Esc" -> "\u001b"; "Tab" -> "\t"
                    "↑" -> if (app) "\u001bOA" else "\u001b[A"; "↓" -> if (app) "\u001bOB" else "\u001b[B"
                    "→" -> if (app) "\u001bOC" else "\u001b[C"; "←" -> if (app) "\u001bOD" else "\u001b[D"
                    else -> k
                })
            },
            onPaste = {
                val t = clipboard.getText()?.text.orEmpty()
                if (t.isNotEmpty()) session.send(if (session.emu.bracketedPaste) "\u001b[200~$t\u001b[201~" else t)
            },
            onCopy = { clipboard.setText(AnnotatedString(session.text())) },
        )
    }
}

@Composable
private fun ExtraKeys(ctrl: Boolean, onCtrl: () -> Unit, onKey: (String) -> Unit, onPaste: () -> Unit, onCopy: () -> Unit) {
    val none = remember { MutableInteractionSource() }
    @Composable fun K(label: String, on: Boolean = false, action: () -> Unit) {
        Text(
            label, fontFamily = FontFamily.Default, fontSize = 15.sp,
            color = if (on) Color(0xFF0E1A1A) else TermMint,
            modifier = Modifier.heightIn(min = 36.dp).background(if (on) TermMint else Color.Transparent).border(1.dp, TermLine)
                .clickable(interactionSource = none, indication = null, onClick = action).padding(horizontal = 10.dp, vertical = 6.dp),
        )
    }
    Row(
        Modifier.fillMaxWidth().background(Color(TermBg)).padding(horizontal = 8.dp, vertical = 6.dp),
        horizontalArrangement = androidx.compose.foundation.layout.Arrangement.spacedBy(6.dp),
    ) {
        for (k in listOf("Esc", "Tab")) K(k) { onKey(k) }
        K("Ctrl", ctrl) { onCtrl() }
        for (k in listOf("↑", "↓", "←", "→", "|", "/", "~", "-")) K(k) { onKey(k) }
        K("Paste") { onPaste() }
        K("Copy") { onCopy() }
    }
}
