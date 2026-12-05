package dev.box

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class ProfileRulesTest {
    @Test fun hostnameKeepsLettersDigitsAndHyphens() {
        assertEquals("my-pad-8", ProfileRules.hostname("  My Pad_8!! "))
        assertEquals("box", ProfileRules.hostname("???"))
        assertEquals("box", ProfileRules.hostname("---"))
        assertEquals(63, ProfileRules.hostname("a".repeat(100)).length)
    }

    @Test fun usernameIsALinuxLoginName() {
        assertEquals("alice", ProfileRules.username(" Alice "))
        assertEquals("bob_1", ProfileRules.username("bob_1"))
        assertEquals("abc", ProfileRules.username("123abc"))      // cannot start with a digit
        assertEquals("", ProfileRules.username("123"))
        assertEquals("", ProfileRules.username("root"))            // root always exists
        assertEquals("", ProfileRules.username(""))
        assertEquals(32, ProfileRules.username("a".repeat(50)).length)
    }

    @Test fun timezoneMustLookLikeAZoneinfoPath() {
        assertEquals("Europe/Berlin", ProfileRules.timezone("Europe/Berlin"))
        assertEquals("America/Argentina/Buenos_Aires", ProfileRules.timezone("America/Argentina/Buenos_Aires"))
        assertEquals("UTC", ProfileRules.timezone("../../etc/passwd"))
        assertEquals("UTC", ProfileRules.timezone("Europe/Berlin; rm -rf /"))
        assertEquals("UTC", ProfileRules.timezone(""))
    }

    @Test fun keyboardIsAnXkbLayoutName() {
        assertEquals("de", ProfileRules.keyboard(" DE "))
        assertEquals("us", ProfileRules.keyboard("x"))
        assertEquals("us", ProfileRules.keyboard(""))
        assertEquals("usreboot", ProfileRules.keyboard("us; reboot"))   // metacharacters are dropped, never passed on
        assertFalse(ProfileRules.keyboard("a b;c").contains(";"))
    }

    @Test fun quotingSurvivesAQuoteInTheValue() {
        assertEquals("'it'\\''s'", ProfileRules.shQuote("it's"))
        assertEquals("''", ProfileRules.shQuote(""))
    }

    @Test fun defaultProfileOnlySetsTheHostname() {
        val c = ProfileRules.setupCommands(Profile(), hasPassword = false)
        assertEquals(1, c.size)
        assertTrue(c[0].contains("/etc/hostname"))
    }

    @Test fun fullProfileCreatesTheUserAndSetsTheTimezoneAndPassword() {
        val p = Profile("pad", "alice", "Europe/Berlin", "de")
        val c = ProfileRules.setupCommands(p, hasPassword = true)
        assertEquals(4, c.size)
        assertTrue(c[1].contains("/usr/share/zoneinfo/Europe/Berlin"))
        assertTrue(c[2].contains("adduser -D -s /bin/sh alice"))
        assertTrue(c[2].contains("addgroup alice"))
        assertTrue(c[3].startsWith("chpasswd < ${ProfileRules.PASSWORD_FILE}"))
    }

    @Test fun thePasswordNeverAppearsInACommand() {
        val c = ProfileRules.setupCommands(Profile("pad", "alice"), hasPassword = true).joinToString("\n")
        assertFalse(c.contains("hunter2"))
        assertTrue(c.contains(ProfileRules.PASSWORD_FILE))
    }

    @Test fun withNoUserThePasswordIsForRoot() {
        assertEquals("root", ProfileRules.passwordTarget(Profile()))
        assertEquals("alice", ProfileRules.passwordTarget(Profile(username = "alice")))
    }

    @Test fun cleanAppliesEveryRule() {
        assertEquals(Profile("pad", "alice", "UTC", "us"), ProfileRules.clean(Profile(" PAD ", "Alice", "bad zone", "?")))
    }
}
