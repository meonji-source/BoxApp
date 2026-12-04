package dev.box

/**
 * A small xterm-style terminal: UTF-8 text, cursor movement, erase, scroll regions, insert/delete,
 * 16/256/true colours, bold/underline/inverse, the alternate screen (vim, htop, less) and scrollback.
 * Everything runs under the lock of this object; the UI reads it with [synchronized].
 */
class TerminalEmulator(cols: Int, rows: Int, private val respond: (String) -> Unit) {
    class Line(n: Int) {
        val ch = IntArray(n) { 32 }
        val fg = IntArray(n)   // 0 = default, else 0xFFRRGGBB
        val bg = IntArray(n)
        val at = IntArray(n)   // BOLD, UNDER, INVERSE
    }

    companion object {
        const val BOLD = 1
        const val UNDER = 2
        const val INVERSE = 4
        private const val MAX_SCROLLBACK = 2000
        private val PALETTE16 = intArrayOf(
            0x2B3B3B, 0xFF6B6B, 0x5FD7A0, 0xF2C14E, 0x6CA8FF, 0xD08CFF, 0x4FD1C5, 0xD6E4E0,
            0x5E7570, 0xFF8A7A, 0xA8F0DC, 0xFFD866, 0x8CC0FF, 0xE0A8FF, 0x7FE8DB, 0xFFFFFF,
        )

        fun palette(i: Int): Int {
            if (i < 16) return 0xFF000000.toInt() or PALETTE16[i]
            if (i < 232) {
                val n = i - 16
                fun level(v: Int) = if (v == 0) 0 else 55 + v * 40
                return 0xFF000000.toInt() or (level(n / 36) shl 16) or (level(n / 6 % 6) shl 8) or level(n % 6)
            }
            val g = 8 + (i - 232) * 10
            return 0xFF000000.toInt() or (g shl 16) or (g shl 8) or g
        }
    }

    var cols = cols; private set
    var rows = rows; private set
    private var screen = Array(rows) { Line(cols) }
    private var primary: Array<Line>? = null          // the normal screen while the alternate one is shown
    val scrollback = ArrayDeque<Line>()
    var curR = 0; private set
    var curC = 0; private set
    private var wrapPending = false
    private var top = 0
    private var bottom = rows - 1
    private var fg = 0
    private var bg = 0
    private var at = 0
    private var savedR = 0
    private var savedC = 0
    private var savedAt = 0
    private var savedFg = 0
    private var savedBg = 0

    var appCursor = false; private set
    var bracketedPaste = false; private set
    var cursorVisible = true; private set
    private var autoWrap = true
    val altScreen get() = primary != null

    // ---- parser state ----
    private var state = 0                    // 0 text, 1 ESC, 2 CSI, 3 OSC, 4 skip one byte, 5 ignore string, 6 ESC inside a string
    private val params = IntArray(24)
    private var np = 0
    private var cur = -1
    private var priv = 0
    private var utfNeed = 0
    private var utfCp = 0

    @Synchronized
    fun feed(b: ByteArray, off: Int, len: Int) {
        for (i in off until off + len) step(b[i].toInt() and 0xFF)
    }

    @Synchronized
    fun feedText(s: String) { val b = s.toByteArray(Charsets.UTF_8); feed(b, 0, b.size) }

    // ---- reading for the UI ----

    /** The line shown at screen row [r] when scrolled back [offset] lines. */
    fun display(r: Int, offset: Int): Line {
        val idx = scrollback.size - offset + r
        return if (idx < 0) Line(cols) else if (idx < scrollback.size) scrollback[idx] else screen[idx - scrollback.size]
    }

    fun maxOffset() = scrollback.size

    @Synchronized
    fun text(): String {
        val sb = StringBuilder()
        fun add(l: Line) {
            var end = l.ch.size
            while (end > 0 && l.ch[end - 1] == 32) end--
            for (i in 0 until end) sb.appendCodePoint(l.ch[i])
            sb.append('\n')
        }
        scrollback.forEach { add(it) }
        screen.forEach { add(it) }
        return sb.toString().trimEnd() + "\n"
    }

    @Synchronized
    fun resize(newCols: Int, newRows: Int) {
        if (newCols == cols && newRows == rows) return
        fun fit(old: Array<Line>): Array<Line> = Array(newRows) { r ->
            val n = Line(newCols)
            if (r < old.size) { val o = old[r]; val m = minOf(o.ch.size, newCols)
                System.arraycopy(o.ch, 0, n.ch, 0, m); System.arraycopy(o.fg, 0, n.fg, 0, m)
                System.arraycopy(o.bg, 0, n.bg, 0, m); System.arraycopy(o.at, 0, n.at, 0, m) }
            n
        }
        screen = fit(screen)
        primary = primary?.let { fit(it) }
        cols = newCols; rows = newRows
        top = 0; bottom = rows - 1
        curR = curR.coerceIn(0, rows - 1); curC = curC.coerceIn(0, cols - 1)
        wrapPending = false
    }

    // ---- the byte stream ----

    private fun step(b: Int) {
        when (state) {
            3, 5 -> { if (b == 7) state = 0 else if (b == 27) state = 6; return }
            6 -> { state = 0; return }
            4 -> { state = 0; return }
        }
        if (b == 27) { state = 1; return }
        if (b == 24 || b == 26) { state = 0; return }
        if (b < 32 || b == 127) { control(b); return }
        when (state) {
            0 -> text(b)
            1 -> escape(b)
            2 -> csiByte(b)
        }
    }

    private fun control(b: Int) {
        if (state != 0 && state != 2) return
        when (b) {
            8 -> { if (curC > 0) curC--; wrapPending = false }
            9 -> { var c = curC + 1; while (c < cols - 1 && c % 8 != 0) c++; curC = minOf(c, cols - 1); wrapPending = false }
            10, 11, 12 -> lineFeed()
            13 -> { curC = 0; wrapPending = false }
        }
    }

    private fun text(b: Int) {
        if (utfNeed > 0) {
            if (b and 0xC0 == 0x80) { utfCp = (utfCp shl 6) or (b and 0x3F); if (--utfNeed == 0) put(utfCp); return }
            utfNeed = 0
        }
        when {
            b < 0x80 -> put(b)
            b and 0xE0 == 0xC0 -> { utfNeed = 1; utfCp = b and 0x1F }
            b and 0xF0 == 0xE0 -> { utfNeed = 2; utfCp = b and 0x0F }
            b and 0xF8 == 0xF0 -> { utfNeed = 3; utfCp = b and 0x07 }
            else -> put(0xFFFD)
        }
    }

    private fun put(cp: Int) {
        if (wrapPending) { if (autoWrap) { curC = 0; lineFeed() }; wrapPending = false }
        val l = screen[curR]
        l.ch[curC] = cp; l.fg[curC] = fg; l.bg[curC] = bg; l.at[curC] = at
        if (curC == cols - 1) wrapPending = autoWrap else curC++
    }

    private fun escape(b: Int) {
        state = 0
        when (b.toChar()) {
            '[' -> { state = 2; np = 0; cur = -1; priv = 0 }
            ']' -> state = 3
            'P', '^', '_', 'X' -> state = 5
            '(', ')', '*', '+', '#', '%' -> state = 4
            '7' -> saveCursor()
            '8' -> restoreCursor()
            'D' -> lineFeed()
            'E' -> { curC = 0; lineFeed() }
            'M' -> reverseIndex()
            'c' -> reset()
        }
    }

    private fun csiByte(b: Int) {
        val c = b.toChar()
        when {
            c in '0'..'9' -> cur = (if (cur < 0) 0 else cur) * 10 + (b - 48)
            c == ';' || c == ':' -> pushParam()
            c == '?' || c == '>' || c == '<' || c == '=' -> priv = b
            b in 0x20..0x2F -> {}
            b in 0x40..0x7E -> { pushParam(); state = 0; csi(c) }
            else -> state = 0
        }
    }

    private fun pushParam() { if (np < params.size) params[np++] = if (cur < 0) 0 else cur; cur = -1 }

    private fun p(i: Int, def: Int) = if (i < np && params[i] > 0) params[i] else def

    private fun csi(c: Char) {
        wrapPending = false
        when (c) {
            'A' -> curR = maxOf(0, curR - p(0, 1))
            'B', 'e' -> curR = minOf(rows - 1, curR + p(0, 1))
            'C', 'a' -> curC = minOf(cols - 1, curC + p(0, 1))
            'D' -> curC = maxOf(0, curC - p(0, 1))
            'E' -> { curC = 0; curR = minOf(rows - 1, curR + p(0, 1)) }
            'F' -> { curC = 0; curR = maxOf(0, curR - p(0, 1)) }
            'G', '`' -> curC = (p(0, 1) - 1).coerceIn(0, cols - 1)
            'H', 'f' -> { curR = (p(0, 1) - 1).coerceIn(0, rows - 1); curC = (p(1, 1) - 1).coerceIn(0, cols - 1) }
            'd' -> curR = (p(0, 1) - 1).coerceIn(0, rows - 1)
            'J' -> eraseDisplay(if (np > 0) params[0] else 0)
            'K' -> eraseLine(if (np > 0) params[0] else 0)
            'L' -> if (curR in top..bottom) { val t = top; top = curR; repeat(p(0, 1)) { scrollDown() }; top = t }
            'M' -> if (curR in top..bottom) { val t = top; top = curR; repeat(p(0, 1)) { scrollUp(false) }; top = t }
            'P' -> deleteChars(p(0, 1))
            '@' -> insertChars(p(0, 1))
            'X' -> { val l = screen[curR]; for (i in curC until minOf(cols, curC + p(0, 1))) blank(l, i) }
            'S' -> repeat(p(0, 1)) { scrollUp(false) }
            'T' -> repeat(p(0, 1)) { scrollDown() }
            'm' -> sgr()
            'r' -> {
                val t = p(0, 1) - 1; val b = (if (np > 1 && params[1] > 0) params[1] else rows) - 1
                if (t in 0 until b && b < rows) { top = t; bottom = b } else { top = 0; bottom = rows - 1 }
                curR = 0; curC = 0
            }
            's' -> saveCursor()
            'u' -> restoreCursor()
            'n' -> when (if (np > 0) params[0] else 0) { 5 -> respond("\u001b[0n"); 6 -> respond("\u001b[${curR + 1};${curC + 1}R") }
            'c' -> if (priv == 0 || priv == '>'.code) respond(if (priv == 0) "\u001b[?1;2c" else "\u001b[>0;0;0c")
            'h' -> modes(true)
            'l' -> modes(false)
        }
    }

    private fun modes(on: Boolean) {
        if (priv != '?'.code) return
        for (i in 0 until np) when (params[i]) {
            1 -> appCursor = on
            7 -> autoWrap = on
            25 -> cursorVisible = on
            47, 1047 -> alt(on, false)
            1049 -> alt(on, true)
            2004 -> bracketedPaste = on
        }
    }

    private fun alt(on: Boolean, cursor: Boolean) {
        if (on && primary == null) {
            if (cursor) saveCursor()
            primary = screen
            screen = Array(rows) { Line(cols) }
            top = 0; bottom = rows - 1
        } else if (!on && primary != null) {
            screen = primary!!; primary = null
            top = 0; bottom = rows - 1
            if (cursor) restoreCursor()
        }
    }

    private fun sgr() {
        if (np == 0) { fg = 0; bg = 0; at = 0; return }
        var i = 0
        while (i < np) {
            val v = params[i]
            when {
                v == 0 -> { fg = 0; bg = 0; at = 0 }
                v == 1 -> at = at or BOLD
                v == 4 -> at = at or UNDER
                v == 7 -> at = at or INVERSE
                v == 22 -> at = at and BOLD.inv()
                v == 24 -> at = at and UNDER.inv()
                v == 27 -> at = at and INVERSE.inv()
                v in 30..37 -> fg = palette(v - 30)
                v == 39 -> fg = 0
                v in 40..47 -> bg = palette(v - 40)
                v == 49 -> bg = 0
                v in 90..97 -> fg = palette(v - 90 + 8)
                v in 100..107 -> bg = palette(v - 100 + 8)
                v == 38 || v == 48 -> {
                    val color: Int
                    if (i + 1 < np && params[i + 1] == 5 && i + 2 < np) { color = palette(params[i + 2].coerceIn(0, 255)); i += 2 }
                    else if (i + 1 < np && params[i + 1] == 2 && i + 4 < np) {
                        color = 0xFF000000.toInt() or ((params[i + 2] and 255) shl 16) or ((params[i + 3] and 255) shl 8) or (params[i + 4] and 255); i += 4
                    } else { i = np; continue }
                    if (v == 38) fg = color else bg = color
                }
            }
            i++
        }
    }

    // ---- screen operations ----

    private fun blank(l: Line, i: Int) { l.ch[i] = 32; l.fg[i] = 0; l.bg[i] = bg; l.at[i] = 0 }

    private fun lineFeed() { if (curR == bottom) scrollUp(true) else if (curR < rows - 1) curR++ }

    private fun reverseIndex() { if (curR == top) scrollDown() else if (curR > 0) curR-- }

    private fun scrollUp(keep: Boolean) {
        val gone = screen[top]
        System.arraycopy(screen, top + 1, screen, top, bottom - top)
        screen[bottom] = Line(cols).also { l -> if (bg != 0) for (i in 0 until cols) l.bg[i] = bg }
        if (keep && top == 0 && bottom == rows - 1 && primary == null) {
            scrollback.addLast(gone)
            while (scrollback.size > MAX_SCROLLBACK) scrollback.removeFirst()
        }
    }

    private fun scrollDown() {
        System.arraycopy(screen, top, screen, top + 1, bottom - top)
        screen[top] = Line(cols).also { l -> if (bg != 0) for (i in 0 until cols) l.bg[i] = bg }
    }

    private fun eraseLine(mode: Int) {
        val l = screen[curR]
        val range = when (mode) { 0 -> curC until cols; 1 -> 0..curC; else -> 0 until cols }
        for (i in range) if (i in 0 until cols) blank(l, i)
    }

    private fun eraseDisplay(mode: Int) {
        when (mode) {
            0 -> { eraseLine(0); for (r in curR + 1 until rows) for (i in 0 until cols) blank(screen[r], i) }
            1 -> { eraseLine(1); for (r in 0 until curR) for (i in 0 until cols) blank(screen[r], i) }
            2 -> for (r in 0 until rows) for (i in 0 until cols) blank(screen[r], i)
            3 -> scrollback.clear()
        }
    }

    private fun deleteChars(n: Int) {
        val l = screen[curR]; val k = minOf(n, cols - curC)
        for (a in listOf(l.ch, l.fg, l.bg, l.at)) System.arraycopy(a, curC + k, a, curC, cols - curC - k)
        for (i in cols - k until cols) blank(l, i)
    }

    private fun insertChars(n: Int) {
        val l = screen[curR]; val k = minOf(n, cols - curC)
        for (a in listOf(l.ch, l.fg, l.bg, l.at)) System.arraycopy(a, curC, a, curC + k, cols - curC - k)
        for (i in curC until curC + k) blank(l, i)
    }

    private fun saveCursor() { savedR = curR; savedC = curC; savedAt = at; savedFg = fg; savedBg = bg }

    private fun restoreCursor() { curR = savedR.coerceIn(0, rows - 1); curC = savedC.coerceIn(0, cols - 1); at = savedAt; fg = savedFg; bg = savedBg; wrapPending = false }

    private fun reset() {
        primary = null
        screen = Array(rows) { Line(cols) }
        top = 0; bottom = rows - 1; curR = 0; curC = 0; fg = 0; bg = 0; at = 0
        appCursor = false; bracketedPaste = false; cursorVisible = true; autoWrap = true; wrapPending = false
    }
}
