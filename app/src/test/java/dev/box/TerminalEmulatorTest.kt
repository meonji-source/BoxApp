package dev.box

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class TerminalEmulatorTest {
    private fun emu(cols: Int = 20, rows: Int = 5, reply: (String) -> Unit = {}) = TerminalEmulator(cols, rows, reply)

    private fun TerminalEmulator.row(r: Int): String =
        buildString { val l = display(r, 0); for (x in 0 until cols) appendCodePoint(l.ch[x]) }.trimEnd()

    @Test fun plainTextAndNewline() {
        val e = emu(); e.feedText("hi\r\nyou")
        assertEquals("hi", e.row(0)); assertEquals("you", e.row(1))
    }

    @Test fun wrapsAtTheRightEdge() {
        val e = emu(); e.feedText("a".repeat(25))
        assertEquals("a".repeat(20), e.row(0)); assertEquals("aaaaa", e.row(1))
    }

    @Test fun cursorAddressing() {
        val e = emu(); e.feedText("\u001b[3;5HX")
        assertEquals("    X", e.row(2)); assertEquals(2, e.curR); assertEquals(5, e.curC)
    }

    @Test fun eraseToEndOfLine() {
        val e = emu(); e.feedText("abcdef\u001b[3D\u001b[K")
        assertEquals("abc", e.row(0))
    }

    @Test fun deleteAndInsertCharacters() {
        val e = emu(); e.feedText("abc\u001b[2D\u001b[P")
        assertEquals("ac", e.row(0))
        e.feedText("\u001b[@X")
        assertEquals("aXc", e.row(0))
    }

    @Test fun colours() {
        val e = emu(); e.feedText("\u001b[31mR\u001b[0mN\u001b[38;2;1;2;3mT\u001b[48;5;196mB")
        val l = e.display(0, 0)
        assertTrue(l.fg[0] != 0); assertEquals(0, l.fg[1])
        assertEquals(0xFF010203.toInt(), l.fg[2])
        assertEquals(TerminalEmulator.palette(196), l.bg[3])
    }

    @Test fun boldUnderlineInverse() {
        val e = emu(); e.feedText("\u001b[1;4;7mX\u001b[0mY")
        val l = e.display(0, 0)
        assertEquals(TerminalEmulator.BOLD or TerminalEmulator.UNDER or TerminalEmulator.INVERSE, l.at[0]); assertEquals(0, l.at[1])
    }

    @Test fun scrollbackKeepsLinesThatScrollOff() {
        val e = emu(); e.feedText((1..7).joinToString("\r\n") { "l$it" })
        assertEquals(2, e.scrollback.size)
        assertEquals("l3", e.row(0)); assertEquals("l7", e.row(4))
        assertEquals("l1", buildString { val l = e.display(0, 2); for (x in 0 until 2) appendCodePoint(l.ch[x]) })
    }

    @Test fun alternateScreenRestoresTheNormalOne() {
        val e = emu(); e.feedText("main\u001b[?1049h\u001b[2J\u001b[HALT")
        assertEquals("ALT", e.row(0)); assertTrue(e.altScreen)
        e.feedText("\u001b[?1049l")
        assertEquals("main", e.row(0)); assertTrue(!e.altScreen)
    }

    @Test fun utf8() {
        val e = emu(); val b = "é€😀".toByteArray(Charsets.UTF_8); e.feed(b, 0, b.size)
        assertEquals("é€😀", e.row(0))
    }

    @Test fun utf8SplitAcrossReads() {
        val e = emu(); val b = "€".toByteArray(Charsets.UTF_8)
        e.feed(b, 0, 1); e.feed(b, 1, 2)
        assertEquals("€", e.row(0))
    }

    @Test fun tabStops() {
        val e = emu(); e.feedText("a\tb")
        assertEquals('b'.code, e.display(0, 0).ch[8])
    }

    @Test fun answersCursorPositionAndDeviceQueries() {
        var got = ""
        val e = emu(reply = { got += it }); e.feedText("ab\u001b[6n")
        assertEquals("\u001b[1;3R", got)
    }

    @Test fun trackedModes() {
        val e = emu(); e.feedText("\u001b[?1h\u001b[?2004h\u001b[?25l")
        assertTrue(e.appCursor); assertTrue(e.bracketedPaste); assertTrue(!e.cursorVisible)
    }

    @Test fun scrollRegionKeepsTheStatusLine() {
        val e = emu(rows = 5)
        e.feedText("\u001b[1;4r\u001b[5;1Hstatus\u001b[1;1H" + (1..6).joinToString("\r\n") { "r$it" })
        assertEquals("status", e.row(4))
        assertEquals("r6", e.row(3))
        assertEquals(0, e.scrollback.size)
    }

    @Test fun oscAndUnknownSequencesAreIgnored() {
        val e = emu(); e.feedText("\u001b]0;title\u0007ok\u001b(Bx\u001bPignored\u001b\\y")
        assertEquals("okxy", e.row(0))
    }

    @Test fun resizeKeepsContentAndClampsTheCursor() {
        val e = emu(20, 5); e.feedText("hello\u001b[5;20H")
        e.resize(10, 3)
        assertEquals("hello", e.row(0)); assertEquals(2, e.curR); assertEquals(9, e.curC)
    }

    @Test fun carriageReturnOverwrites() {
        val e = emu(); e.feedText("abc\rX")
        assertEquals("Xbc", e.row(0))
    }
}
