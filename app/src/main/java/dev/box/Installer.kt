package dev.box

import androidx.activity.compose.BackHandler
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Button
import androidx.compose.material3.Checkbox
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.LocalContentColor
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Typography
import androidx.compose.material3.RadioButton
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.text.input.VisualTransformation
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

// A bright, guided installer. Setup (Bios.kt) stays the dark firmware-style screen; this one is what a
// distribution's installer looks like: a list of steps down the side, one question at a time.

private val InPage = Color(0xFFF4F6FA)
private val InCard = Color(0xFFFFFFFF)
private val InInk = Color(0xFF171A21)
private val InMuted = Color(0xFF5F6675)
private val InAccent = Color(0xFF3457D5)
private val InSoft = Color(0xFFE8ECFB)
private val InRule = Color(0xFFDDE1EA)
private val InGood = Color(0xFF1E8E5A)
private val InBad = Color(0xFFC0392B)
private val InConsole = Color(0xFF10131A)
private val InConsoleInk = Color(0xFFD7DEEA)

private enum class Step(val title: String, val about: String) {
    WELCOME("Welcome", "Choose where the Linux system comes from."),
    KEYBOARD("Keyboard", "The layout the desktop uses for a connected keyboard."),
    ACCOUNT("Account", "Who this computer is set up for."),
    TIMEZONE("Timezone", "Used for the clock."),
    DESKTOP("Desktop", "The desktop that starts after the restart."),
    DRIVERS("Drivers", "GPU drivers for the Adreno 825. They are already inside the app."),
    INSTALL("Install", "Review your choices, then install."),
}

private val Layouts = listOf(
    "us" to "English (US)", "gb" to "English (UK)", "ph" to "Filipino", "de" to "German", "fr" to "French",
    "es" to "Spanish", "it" to "Italian", "pt" to "Portuguese", "jp" to "Japanese", "ru" to "Russian",
)

private val Zones = listOf(
    "UTC", "Asia/Manila", "Asia/Singapore", "Asia/Tokyo", "Asia/Kolkata", "Europe/London", "Europe/Berlin",
    "Europe/Paris", "America/New_York", "America/Chicago", "America/Los_Angeles", "Australia/Sydney",
)

private val Sources = InstallSource.values().toList()   // the index is the enum's ordinal (BoxState.bootSource)

@Composable
fun InstallerScreen(c: BoxController) {
    val s = c.state
    var index by rememberSaveable { mutableIntStateOf(0) }
    var started by rememberSaveable { mutableStateOf(false) }
    var sourceIx by rememberSaveable { mutableIntStateOf(s.bootSource.ordinal) }
    var desktopIx by rememberSaveable { mutableIntStateOf(0) }
    var hostname by rememberSaveable { mutableStateOf(s.profile.hostname) }
    var username by rememberSaveable { mutableStateOf(s.profile.username) }
    var pw by remember { mutableStateOf("") }          // not saved anywhere; lost if the screen is recreated
    var pw2 by remember { mutableStateOf("") }
    var turnip by rememberSaveable { mutableStateOf(s.health.bundledTurnip != null) }
    var zink by rememberSaveable { mutableStateOf(s.health.bundledZink != null) }

    val steps = Step.values()
    val step = steps[index]
    val source = Sources[sourceIx]
    val desktop = if (desktopIx == 1) DesktopKind.KDE else DesktopKind.LABWC
    val finished = started && !s.busy
    val done = finished && s.installResult == 1
    val failed = finished && !done
    val mismatch = pw != pw2
    val drivers = buildSet { if (turnip) add(Driver.TURNIP); if (zink) add(Driver.ZINK) }
    val canNext = when (step) {
        Step.WELCOME -> when (source) {
            InstallSource.FILE -> s.mediaName.isNotEmpty()
            InstallSource.LINK -> s.url.isNotBlank()
            InstallSource.ALPINE, InstallSource.UBUNTU -> true
        }
        Step.ACCOUNT -> !mismatch
        else -> true
    }

    fun commitAccount() {
        c.setProfile(s.profile.copy(hostname = hostname, username = username))
        c.setPassword(pw)
    }

    BackHandler {
        when {
            started && s.busy -> {}                 // an install cannot be interrupted
            done -> c.restart()
            started -> started = false              // failed: back to the summary
            index > 0 -> index--
            else -> c.closeInstaller()
        }
    }

    MaterialTheme(typography = Typography(), colorScheme = lightColorScheme(primary = InAccent, onPrimary = Color.White, background = InPage, surface = InCard, onSurface = InInk, onBackground = InInk)) {
        CompositionLocalProvider(LocalContentColor provides InInk) {
            BoxWithConstraints(Modifier.fillMaxSize().background(InPage)) {
                val wide = maxWidth >= 720.dp
                Row(Modifier.fillMaxSize()) {
                    if (wide) Rail(if (started) steps.size else index)
                    Column(Modifier.weight(1f).fillMaxHeight()) {
                        Column(Modifier.fillMaxWidth().background(InCard).padding(horizontal = 24.dp, vertical = 16.dp)) {
                            Text(
                                if (started) "Installing" else step.title,
                                fontSize = 24.sp, fontWeight = FontWeight.Bold,
                            )
                            Text(
                                if (started) "Keep Box open until it finishes." else step.about,
                                color = InMuted, fontSize = 14.sp,
                            )
                        }
                        Box(Modifier.fillMaxWidth().height(1.dp).background(InRule))
                        Column(Modifier.weight(1f).fillMaxWidth().verticalScroll(rememberScrollState()).padding(24.dp)) {
                            if (started) Installing(s, done, failed)
                            else when (step) {
                                Step.WELCOME -> WelcomeStep(c, sourceIx) { sourceIx = it }
                                Step.KEYBOARD -> KeyboardStep(c)
                                Step.ACCOUNT -> AccountStep(hostname, { hostname = it }, username, { username = it }, pw, { pw = it }, pw2, { pw2 = it }, mismatch)
                                Step.TIMEZONE -> TimezoneStep(c)
                                Step.DESKTOP -> DesktopStep(desktopIx) { desktopIx = it }
                                Step.DRIVERS -> DriversStep(s, turnip, { turnip = it }, zink, { zink = it })
                                Step.INSTALL -> SummaryStep(s, source, desktop, hostname, username, pw.isNotEmpty(), drivers)
                            }
                        }
                        Box(Modifier.fillMaxWidth().height(1.dp).background(InRule))
                        Row(
                            Modifier.fillMaxWidth().background(InCard).padding(16.dp),
                            horizontalArrangement = Arrangement.End, verticalAlignment = Alignment.CenterVertically,
                        ) {
                            if (!started) {
                                OutlinedButton(onClick = { if (index > 0) index-- else c.closeInstaller() }) { Text(if (index == 0) "Cancel" else "Back") }
                                Spacer(Modifier.width(12.dp))
                                if (step == Step.INSTALL) {
                                    Button(onClick = { commitAccount(); started = true; c.runInstall(source, drivers, desktop) }, enabled = !s.busy) { Text("Install") }
                                } else {
                                    Button(onClick = { if (step == Step.ACCOUNT) commitAccount(); index++ }, enabled = canNext) { Text("Next") }
                                }
                            } else if (failed) {
                                OutlinedButton(onClick = { started = false }) { Text("Back") }
                            } else if (done) {
                                Button(onClick = { c.restart() }) { Text("Restart now") }
                            }
                        }
                    }
                }
            }
        }
    }
}

// ---------------------------------------------------------------- the list of steps down the side

@Composable
private fun Rail(current: Int) {
    Column(Modifier.width(220.dp).fillMaxHeight().background(InCard).padding(20.dp)) {
        Text("Box", fontSize = 28.sp, fontWeight = FontWeight.Bold, color = InAccent)
        Text("Installer", color = InMuted)
        Spacer(Modifier.height(24.dp))
        Step.values().forEachIndexed { i, st ->
            val now = i == current
            val past = i < current
            Row(Modifier.fillMaxWidth().padding(vertical = 6.dp), verticalAlignment = Alignment.CenterVertically) {
                Box(
                    Modifier.size(22.dp).background(if (now) InAccent else if (past) InGood else InRule, CircleShape),
                    contentAlignment = Alignment.Center,
                ) { Text(if (past) "✓" else "${i + 1}", color = if (now || past) Color.White else InMuted, fontSize = 12.sp) }
                Spacer(Modifier.width(10.dp))
                Text(st.title, color = if (now) InInk else InMuted, fontWeight = if (now) FontWeight.Bold else FontWeight.Normal)
            }
        }
    }
}

// ---------------------------------------------------------------- the steps

@Composable
private fun WelcomeStep(c: BoxController, sourceIx: Int, onSource: (Int) -> Unit) {
    val s = c.state
    if (s.health.system) Notice("A system is already installed. Installing replaces everything in it.")
    val from = when (Sources[sourceIx]) {
        InstallSource.ALPINE -> "Alpine Linux 3.22 minimal, downloaded when the install starts."
        InstallSource.UBUNTU -> "Ubuntu 26.04 minimal (glibc), downloaded when the install starts."
        InstallSource.FILE -> s.mediaName.ifEmpty { "an image file" }
        InstallSource.LINK -> s.url.ifBlank { "an image link" }
    }
    Choice(true, "Booted from an image", from, onClick = {})
    Text("The next steps set up the keyboard, your account, the timezone, the desktop and the GPU drivers. Nothing is installed until the last step.", color = InMuted, fontSize = 14.sp)
}

@Composable
private fun KeyboardStep(c: BoxController) {
    val p = c.state.profile
    for ((code, name) in Layouts) Choice(p.keyboard == code, name, code, onClick = { c.setProfile(p.copy(keyboard = code)) })
}

@Composable
private fun AccountStep(
    hostname: String, onHost: (String) -> Unit, username: String, onUser: (String) -> Unit,
    pw: String, onPw: (String) -> Unit, pw2: String, onPw2: (String) -> Unit, mismatch: Boolean,
) {
    Field(hostname, "Computer name", onHost)
    Field(username, "Username (leave empty for root only)", onUser)
    Field(pw, "Password", onPw, secret = true)
    Field(pw2, "Confirm password", onPw2, secret = true, error = mismatch)
    if (mismatch) Text("The passwords do not match.", color = InBad, fontSize = 13.sp)
    Text(
        "The password is used once to create the account and is not stored. The password belongs to ${ProfileRules.passwordTarget(ProfileRules.clean(Profile(username = username)))}.",
        color = InMuted, fontSize = 13.sp, modifier = Modifier.padding(top = 8.dp),
    )
}

@Composable
private fun TimezoneStep(c: BoxController) {
    val p = c.state.profile
    var other by remember { mutableStateOf(p.timezone !in Zones) }
    var text by remember { mutableStateOf(p.timezone) }
    for (z in Zones) Choice(!other && p.timezone == z, z, "", onClick = { other = false; c.setProfile(p.copy(timezone = z)) })
    Choice(other, "Other", "Any name such as Europe/Rome. An unknown name falls back to UTC.", onClick = { other = true }) {
        Field(text, "Region/City", { text = it; c.setProfile(p.copy(timezone = it)) })
    }
}

@Composable
private fun DesktopStep(selected: Int, onSelect: (Int) -> Unit) {
    Choice(selected == 0, "Minimal desktop", "The labwc window manager with the foot terminal. Light and quick to start.", onClick = { onSelect(0) })
    Choice(
        selected == 1, "KDE Plasma 6 (experimental)",
        "The full Plasma desktop. It downloads well over a gigabyte, takes a while to install and to start, and is drawn in software, so it is slower than the minimal desktop. The minimal desktop is installed too, as a fallback.",
        onClick = { onSelect(1) },
    )
}

@Composable
private fun DriversStep(s: BoxState, turnip: Boolean, onTurnip: (Boolean) -> Unit, zink: Boolean, onZink: (Boolean) -> Unit) {
    for (d in Driver.values()) {
        val bundled = s.health.bundled(d)
        val on = if (d == Driver.TURNIP) turnip else zink
        CheckRow(
            on, "${d.title} (${if (d == Driver.TURNIP) "Vulkan" else "OpenGL"})",
            "${d.subtitle}. " + if (bundled != null) "Version ${bundled.ifEmpty { "build" }}, no download." else "Not in this build of Box.",
            enabled = bundled != null,
        ) { if (d == Driver.TURNIP) onTurnip(it) else onZink(it) }
    }
    Text("Without the drivers, programs still run but draw on the CPU.", color = InMuted, fontSize = 13.sp, modifier = Modifier.padding(top = 8.dp))
}

@Composable
private fun SummaryStep(s: BoxState, source: InstallSource, desktop: DesktopKind, hostname: String, username: String, hasPassword: Boolean, drivers: Set<Driver>) {
    val p = ProfileRules.clean(Profile(hostname, username, s.profile.timezone, s.profile.keyboard))
    val layout = Layouts.firstOrNull { it.first == p.keyboard }?.second ?: p.keyboard
    if (s.health.system) Notice("A system is already installed. Installing replaces everything in it.")
    val rows = listOf(
        "System" to when (source) {
            InstallSource.ALPINE -> "Alpine Linux 3.22, downloaded"
            InstallSource.UBUNTU -> "Ubuntu 26.04, downloaded"
            InstallSource.FILE -> "Image file: ${s.mediaName}"
            InstallSource.LINK -> "Image link: ${s.url.trim()}"
        },
        "Desktop" to if (desktop == DesktopKind.KDE) "KDE Plasma 6 (experimental), with the minimal desktop as a fallback" else "Minimal (labwc, foot)",
        "GPU drivers" to if (drivers.isEmpty()) "none" else drivers.joinToString(", ") { it.title },
        "Account" to "${p.username.ifEmpty { "root" }}@${p.hostname}, " + if (hasPassword) "password set" else "no password",
        "Timezone" to p.timezone,
        "Keyboard" to layout,
        "Free space" to s.info.freeStorage.ifEmpty { "unknown" },
    )
    Surface(color = InCard, shape = RoundedCornerShape(10.dp), border = BorderStroke(1.dp, InRule), modifier = Modifier.fillMaxWidth()) {
        Column(Modifier.padding(16.dp)) {
            rows.forEachIndexed { i, (k, v) ->
                Row(Modifier.fillMaxWidth().padding(vertical = 6.dp)) {
                    Text(k, color = InMuted, modifier = Modifier.width(110.dp))
                    Text(v, fontWeight = FontWeight.Medium, modifier = Modifier.weight(1f))
                }
                if (i < rows.lastIndex) Box(Modifier.fillMaxWidth().height(1.dp).background(InRule))
            }
        }
    }
}

@Composable
private fun Installing(s: BoxState, done: Boolean, failed: Boolean) {
    Text(
        when { failed -> "Installation failed"; done -> "Installation complete"; else -> "Installing..." },
        fontSize = 22.sp, fontWeight = FontWeight.Bold, color = if (failed) InBad else if (done) InGood else InInk,
    )
    Text(s.step.ifEmpty { s.status }, color = InMuted, modifier = Modifier.padding(top = 4.dp, bottom = 12.dp))
    if (!done && !failed) {
        if (s.progress >= 0f) LinearProgressIndicator(progress = { s.progress.coerceIn(0.02f, 1f) }, modifier = Modifier.fillMaxWidth().height(8.dp), color = InAccent, trackColor = InRule)
        else LinearProgressIndicator(modifier = Modifier.fillMaxWidth().height(8.dp), color = InAccent, trackColor = InRule)
    }
    if (done) Text("Restart to boot into the new system. Box shows its start-up screen and then starts the desktop.")
    if (failed) Text("Something went wrong. The last lines are below. Back returns to the summary so you can try again.", color = InBad)
    Spacer(Modifier.height(12.dp))
    Surface(color = InConsole, shape = RoundedCornerShape(8.dp), modifier = Modifier.fillMaxWidth()) {
        Text(
            s.log.trimEnd().lines().takeLast(16).joinToString("\n") { it.take(110) },
            color = InConsoleInk, fontFamily = FontFamily.Monospace, fontSize = 12.sp, modifier = Modifier.padding(12.dp),
        )
    }
}

// ---------------------------------------------------------------- small pieces

@Composable
private fun Notice(text: String) {
    Surface(color = Color(0xFFFFF4E5), shape = RoundedCornerShape(10.dp), border = BorderStroke(1.dp, Color(0xFFF0C27B)), modifier = Modifier.fillMaxWidth().padding(bottom = 8.dp)) {
        Text(text, color = Color(0xFF7A4B00), modifier = Modifier.padding(12.dp), fontSize = 14.sp)
    }
}

@Composable
private fun Choice(selected: Boolean, title: String, subtitle: String, enabled: Boolean = true, onClick: () -> Unit, extra: (@Composable () -> Unit)? = null) {
    Surface(
        color = if (selected) InSoft else InCard,
        shape = RoundedCornerShape(10.dp),
        border = BorderStroke(1.dp, if (selected) InAccent else InRule),
        modifier = Modifier.fillMaxWidth().padding(vertical = 4.dp).clickable(enabled = enabled, onClick = onClick),
    ) {
        Column(Modifier.padding(12.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                RadioButton(selected = selected, onClick = null, enabled = enabled)
                Spacer(Modifier.width(8.dp))
                Column(Modifier.weight(1f)) {
                    Text(title, fontWeight = FontWeight.SemiBold, color = if (enabled) InInk else InMuted)
                    if (subtitle.isNotEmpty()) Text(subtitle, color = InMuted, fontSize = 13.sp)
                }
            }
            if (extra != null) {
                Spacer(Modifier.height(8.dp))
                extra()
            }
        }
    }
}

@Composable
private fun CheckRow(checked: Boolean, title: String, subtitle: String, enabled: Boolean = true, onChange: (Boolean) -> Unit) {
    Surface(
        color = if (checked) InSoft else InCard,
        shape = RoundedCornerShape(10.dp),
        border = BorderStroke(1.dp, if (checked) InAccent else InRule),
        modifier = Modifier.fillMaxWidth().padding(vertical = 4.dp).clickable(enabled = enabled) { onChange(!checked) },
    ) {
        Row(Modifier.padding(12.dp), verticalAlignment = Alignment.CenterVertically) {
            Checkbox(checked = checked, onCheckedChange = null, enabled = enabled)
            Spacer(Modifier.width(8.dp))
            Column(Modifier.weight(1f)) {
                Text(title, fontWeight = FontWeight.SemiBold, color = if (enabled) InInk else InMuted)
                Text(subtitle, color = InMuted, fontSize = 13.sp)
            }
        }
    }
}

@Composable
private fun Field(value: String, label: String, onChange: (String) -> Unit, secret: Boolean = false, error: Boolean = false) {
    OutlinedTextField(
        value = value, onValueChange = onChange, label = { Text(label) }, singleLine = true, isError = error,
        visualTransformation = if (secret) PasswordVisualTransformation() else VisualTransformation.None,
        modifier = Modifier.fillMaxWidth().padding(vertical = 4.dp),
    )
}
