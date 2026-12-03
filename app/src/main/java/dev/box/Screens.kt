package dev.box

import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.CheckCircle
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

// ---------------------------------------------------------------- state and what the screens can ask for

data class Health(
    val installed: Boolean = false,
    val name: String = "",
    val gpu: Boolean = false,
    val mesa: Boolean = false,
    val desktop: Boolean = false,
)

data class Svc(val name: String, val active: String, val sub: String, val description: String)

class BoxState {
    var services by mutableStateOf(emptyList<Svc>())
    var servicesOn by mutableStateOf(false)
    var log by mutableStateOf("")
    var busy by mutableStateOf(false)
    var status by mutableStateOf("")
    var health by mutableStateOf(Health())
    var url by mutableStateOf("")
    var cmd by mutableStateOf("uname -a; id; ls /")
    var verbose by mutableStateOf(false)
}

interface BoxController {
    val state: BoxState
    fun usePreset(alpine: Boolean)
    fun installSystem()
    fun openDriverPage()
    fun pickAddon()
    fun testGpu()
    fun installAddonFromUrl()
    fun installDemos()
    fun installGpuDemo()
    fun installDesktop()
    fun startDesktop()
    fun servicesToggle()
    fun servicesRefresh()
    fun serviceAction(verb: String, name: String)
    fun show(command: String, fullscreen: Boolean = false)
    fun showOpenGlTriangle()
    fun useCommand(kind: Int)
    fun runCommand()
    fun runOnScreen()
    fun diagProbe()
    fun diagSeccomp()
    fun diagBench()
    fun diagBenchNative()
    fun copyLog()
    fun clearLog()
}

// ---------------------------------------------------------------- theme (light, one accent: ink)

private val Ink = Color(0xFF16181D)
private val Muted = Color(0xFF6B7280)
private val Paper = Color(0xFFF7F7F5)
private val Line = Color(0xFFE3E4E8)
private val Edge = Color(0xFFD4D6DB)
private val Well = Color(0xFFEEEEEA)
private val Ok = Color(0xFF1F9D6B)

private val BoxColors = lightColorScheme(
    primary = Ink,
    onPrimary = Color.White,
    primaryContainer = Line,
    onPrimaryContainer = Ink,
    secondaryContainer = Well,
    onSecondaryContainer = Ink,
    background = Paper,
    onBackground = Ink,
    surface = Paper,
    onSurface = Ink,
    surfaceVariant = Well,
    onSurfaceVariant = Muted,
    outline = Edge,
    outlineVariant = Line,
    error = Color(0xFFB3261E),
)

@Composable
fun BoxTheme(content: @Composable () -> Unit) {
    MaterialTheme(colorScheme = BoxColors, content = content)
}

// ---------------------------------------------------------------- building blocks

/** A flat section: a hairline, then a title and its controls. */
@Composable
private fun Panel(title: String? = null, subtitle: String? = null, content: @Composable ColumnScope.() -> Unit) {
    Column(Modifier.fillMaxWidth()) {
        Box(Modifier.fillMaxWidth().height(1.dp).background(Line))
        Column(Modifier.padding(vertical = 20.dp), verticalArrangement = Arrangement.spacedBy(12.dp)) {
            if (title != null) Text(title, style = MaterialTheme.typography.titleMedium, fontWeight = FontWeight.SemiBold)
            if (subtitle != null) Text(subtitle, style = MaterialTheme.typography.bodySmall, color = Muted)
            content()
        }
    }
}

@Composable
private fun Primary(label: String, enabled: Boolean, modifier: Modifier = Modifier, onClick: () -> Unit) {
    Button(
        onClick = onClick, enabled = enabled, shape = RoundedCornerShape(50),
        contentPadding = PaddingValues(horizontal = 28.dp),
        modifier = modifier.heightIn(min = 52.dp),
    ) { Text(label, fontWeight = FontWeight.SemiBold) }
}

@Composable
private fun Secondary(label: String, enabled: Boolean, modifier: Modifier = Modifier, onClick: () -> Unit) {
    OutlinedButton(
        onClick = onClick, enabled = enabled, shape = RoundedCornerShape(50),
        border = BorderStroke(1.dp, Edge),
        contentPadding = PaddingValues(horizontal = 18.dp),
        modifier = modifier.heightIn(min = 48.dp),
    ) { Text(label) }
}

@Composable
private fun Header(title: String, s: BoxState) {
    Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
        Text(title, style = MaterialTheme.typography.headlineLarge, fontWeight = FontWeight.Bold, letterSpacing = (-0.5).sp)
        Text(s.status, style = MaterialTheme.typography.bodyMedium, color = Muted)
        Box(Modifier.fillMaxWidth().padding(top = 8.dp).height(4.dp)) {
            if (s.busy) LinearProgressIndicator(Modifier.fillMaxWidth(), color = Ink, trackColor = Line)
        }
    }
}

@Composable
private fun ScrollPage(modifier: Modifier, content: @Composable ColumnScope.() -> Unit) {
    Column(
        modifier.verticalScroll(rememberScrollState()).padding(horizontal = 24.dp, vertical = 8.dp),
        verticalArrangement = Arrangement.spacedBy(16.dp),
        content = content,
    )
}

// ---------------------------------------------------------------- app shell: text navigation, no icons

private val tabLabels = listOf("Home", "Set up", "Run", "Services", "Diagnostics")

@Composable
fun BoxApp(c: BoxController) {
    var tab by rememberSaveable { mutableIntStateOf(0) }
    BoxWithConstraints(Modifier.fillMaxSize().background(Paper)) {
        val wide = maxWidth >= 720.dp
        Column(Modifier.fillMaxSize()) {
            if (wide) {
                Row(Modifier.fillMaxWidth().height(72.dp).padding(horizontal = 32.dp), verticalAlignment = Alignment.CenterVertically) {
                    Text("Box", Modifier.weight(1f), fontSize = 20.sp, fontWeight = FontWeight.Bold)
                    tabLabels.forEachIndexed { i, label -> NavLink(label, tab == i) { tab = i } }
                }
            } else {
                Text("Box", Modifier.padding(start = 24.dp, top = 16.dp, bottom = 4.dp), fontSize = 20.sp, fontWeight = FontWeight.Bold)
            }
            Page(c, tab, wide, { tab = it }, Modifier.weight(1f).fillMaxWidth())
            if (!wide) {
                Box(Modifier.fillMaxWidth().height(1.dp).background(Line))
                Row(Modifier.fillMaxWidth().height(64.dp)) {
                    tabLabels.forEachIndexed { i, label ->
                        Box(
                            Modifier.weight(1f).fillMaxHeight().clickable(role = Role.Tab) { tab = i },
                            contentAlignment = Alignment.Center,
                        ) {
                            if (tab == i) Box(Modifier.align(Alignment.TopCenter).fillMaxWidth().height(2.dp).background(Ink))
                            Text(label, fontSize = 13.sp, fontWeight = if (tab == i) FontWeight.SemiBold else FontWeight.Normal, color = if (tab == i) Ink else Muted)
                        }
                    }
                }
            }
        }
    }
}

@Composable
private fun NavLink(label: String, selected: Boolean, onClick: () -> Unit) {
    Column(
        Modifier.width(IntrinsicSize.Max).heightIn(min = 44.dp).clickable(role = Role.Tab, onClick = onClick).padding(horizontal = 14.dp),
        horizontalAlignment = Alignment.CenterHorizontally,
        verticalArrangement = Arrangement.Center,
    ) {
        Text(label, fontSize = 15.sp, fontWeight = if (selected) FontWeight.SemiBold else FontWeight.Normal, color = if (selected) Ink else Muted)
        Box(Modifier.padding(top = 4.dp).fillMaxWidth().height(2.dp).background(if (selected) Ink else Color.Transparent))
    }
}

@Composable
private fun Page(c: BoxController, tab: Int, wide: Boolean, onTab: (Int) -> Unit, modifier: Modifier) {
    if (tab == 0) {
        HomeScreen(c, onTab, modifier)
    } else if (wide) {
        Row(modifier) {
            Section(c, tab, Modifier.weight(1f).fillMaxHeight())
            Console(c, Modifier.weight(1f).fillMaxHeight().padding(top = 8.dp, end = 32.dp, bottom = 24.dp))
        }
    } else {
        Column(modifier) {
            Section(c, tab, Modifier.weight(1f).fillMaxWidth())
            Console(c, Modifier.fillMaxWidth().height(200.dp).padding(start = 16.dp, end = 16.dp, bottom = 12.dp))
        }
    }
}

@Composable
private fun Section(c: BoxController, tab: Int, modifier: Modifier) {
    when (tab) {
        1 -> SetUpScreen(c, modifier)
        2 -> RunScreen(c, modifier)
        3 -> ServicesScreen(c, modifier)
        else -> DiagnosticsScreen(c, modifier)
    }
}

// ---------------------------------------------------------------- Home: the state, then the one next action

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun HomeScreen(c: BoxController, onTab: (Int) -> Unit, modifier: Modifier) {
    val s = c.state
    val h = s.health
    val ready = h.installed && h.desktop
    Box(modifier, contentAlignment = Alignment.Center) {
        Column(
            Modifier.verticalScroll(rememberScrollState()).padding(horizontal = 24.dp, vertical = 16.dp),
            horizontalAlignment = Alignment.CenterHorizontally,
            verticalArrangement = Arrangement.spacedBy(16.dp),
        ) {
            Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                Box(Modifier.size(8.dp).clip(CircleShape).background(if (ready) Ok else Color(0xFFD9A441)))
                Text(if (s.busy) s.status else if (ready) "All set" else if (h.installed) "Almost there" else "Not set up yet", fontSize = 14.sp, color = Muted)
            }
            Text(
                if (ready) "Desktop ready" else "Set up Box",
                style = MaterialTheme.typography.displayMedium, fontWeight = FontWeight.Bold,
                letterSpacing = (-1.5).sp, textAlign = TextAlign.Center,
            )
            Text(
                if (ready) "labwc with a foot terminal, full screen."
                else if (h.installed) "Install the desktop packages to start a session."
                else "Install a Linux system first, then the desktop.",
                fontSize = 17.sp, color = Muted, textAlign = TextAlign.Center,
            )
            if (ready) Primary("Start desktop", enabled = !s.busy, modifier = Modifier.padding(top = 8.dp)) { c.startDesktop() }
            else Primary("Go to Set up", enabled = true, modifier = Modifier.padding(top = 8.dp)) { onTab(1) }
            FlowRow(
                Modifier.padding(top = 16.dp),
                horizontalArrangement = Arrangement.spacedBy(10.dp, Alignment.CenterHorizontally),
                verticalArrangement = Arrangement.spacedBy(10.dp),
            ) {
                Chip("Terminal") { c.show("foot") }
                Chip("Vulkan cube") { c.show("MESA_VK_WSI_DEBUG=sw vkcube --wsi wayland") }
                Chip("OpenGL triangle") { c.showOpenGlTriangle() }
                Chip("Moving shapes") { c.show("weston-simple-shm") }
                Chip("Flower") { c.show("weston-flower") }
                Chip("Input test") { c.show("stdbuf -oL weston-eventdemo") }
            }
            val facts = listOfNotNull(
                h.name.ifEmpty { null },
                if (h.gpu) "Turnip" else null,
                if (h.mesa) "Mesa + Zink" else null,
                if (h.desktop) "labwc" else null,
            ).joinToString(" · ")
            if (facts.isNotEmpty()) Text(facts, fontFamily = FontFamily.Monospace, fontSize = 12.sp, color = Muted, modifier = Modifier.padding(top = 16.dp), textAlign = TextAlign.Center)
        }
    }
}

@Composable
private fun Chip(label: String, onClick: () -> Unit) {
    OutlinedButton(
        onClick = onClick, shape = RoundedCornerShape(50), border = BorderStroke(1.dp, Edge),
        contentPadding = PaddingValues(horizontal = 18.dp), modifier = Modifier.heightIn(min = 44.dp),
    ) { Text(label, fontSize = 14.sp) }
}

// ---------------------------------------------------------------- Set up: finished steps fold to one line

@Composable
private fun Step(
    n: Int, title: String, sub: String, done: Boolean, action: String,
    expanded: Boolean, onToggle: () -> Unit, content: @Composable ColumnScope.() -> Unit,
) {
    Column(Modifier.fillMaxWidth()) {
        Box(Modifier.fillMaxWidth().height(1.dp).background(if (expanded) Ink else Line))
        Row(
            Modifier.fillMaxWidth().clickable(role = Role.Button, onClick = onToggle).padding(vertical = 20.dp),
            verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(16.dp),
        ) {
            if (done) Icon(Icons.Filled.CheckCircle, contentDescription = "Done", tint = Ok, modifier = Modifier.size(28.dp))
            else Box(Modifier.size(28.dp).clip(CircleShape).background(Ink), contentAlignment = Alignment.Center) {
                Text("$n", color = Color.White, fontSize = 13.sp, fontWeight = FontWeight.Bold)
            }
            Column(Modifier.weight(1f)) {
                Text(title, fontSize = 18.sp, fontWeight = FontWeight.SemiBold)
                Text(sub, fontSize = 14.sp, color = Muted)
            }
            Text(if (expanded) "Hide" else action, fontSize = 14.sp, fontWeight = FontWeight.SemiBold)
        }
        if (expanded) Column(Modifier.padding(start = 44.dp, bottom = 24.dp), verticalArrangement = Arrangement.spacedBy(12.dp), content = content)
    }
}

@Composable
private fun SetUpScreen(c: BoxController, modifier: Modifier) {
    val s = c.state
    val h = s.health
    // The first unfinished step opens by itself; tapping a step opens or closes it.
    val firstOpen = if (!h.installed) 0 else if (!h.desktop) 2 else -1
    var open by rememberSaveable { mutableIntStateOf(-2) }
    val current = if (open == -2) firstOpen else open
    fun toggle(i: Int) { open = if (current == i) -1 else i }
    val tail = if (s.busy) s.log.trimEnd().lines().takeLast(3).joinToString("\n") else ""
    ScrollPage(modifier) {
        Header("Set up", s)
        if (tail.isNotEmpty()) Text(
            tail, fontFamily = FontFamily.Monospace, fontSize = 12.sp, lineHeight = 17.sp,
            modifier = Modifier.fillMaxWidth().clip(RoundedCornerShape(12.dp)).background(Well).padding(14.dp),
        )
        Step(1, "Linux system", if (h.installed) h.name.ifEmpty { "Installed" } else "Pick a preset or paste a link", h.installed, if (h.installed) "Replace" else "Set up", current == 0, { toggle(0) }) {
            Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                Secondary("Alpine (small)", enabled = true, modifier = Modifier.weight(1f)) { c.usePreset(true) }
                Secondary("Debian (for GPU)", enabled = true, modifier = Modifier.weight(1f)) { c.usePreset(false) }
            }
            OutlinedTextField(
                value = s.url, onValueChange = { s.url = it },
                label = { Text("Image URL (.tar.gz or .tar.xz, arm64)") },
                singleLine = true, shape = RoundedCornerShape(12.dp), modifier = Modifier.fillMaxWidth(),
            )
            Primary("Download and install", enabled = !s.busy) { c.installSystem() }
        }
        Step(2, "GPU driver", if (h.gpu) "Turnip installed" else "Optional. Musl file for Alpine, glibc for Debian", h.gpu, if (h.gpu) "Change" else "Set up", current == 1, { toggle(1) }) {
            Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                Secondary("Open download page", enabled = true, modifier = Modifier.weight(1f)) { c.openDriverPage() }
                Primary("Choose file", enabled = !s.busy, modifier = Modifier.weight(1f)) { c.pickAddon() }
            }
            Secondary("Test the GPU (Alpine, after GPU packages)", enabled = !s.busy, modifier = Modifier.fillMaxWidth()) { c.testGpu() }
            TextButton(onClick = { c.installAddonFromUrl() }, enabled = !s.busy) { Text("Install from the URL in step 1 instead") }
        }
        Step(3, "Desktop and demos", if (h.desktop) "labwc installed" else "labwc, foot and the demo programs", h.desktop, if (h.desktop) "Reinstall" else "Set up", current == 2, { toggle(2) }) {
            Primary("Install desktop (labwc + terminal)", enabled = !s.busy, modifier = Modifier.fillMaxWidth()) { c.installDesktop() }
            Secondary("Install demo programs", enabled = !s.busy, modifier = Modifier.fillMaxWidth()) { c.installDemos() }
            Secondary("Install GPU demo (vkcube)", enabled = !s.busy, modifier = Modifier.fillMaxWidth()) { c.installGpuDemo() }
        }
        Box(Modifier.fillMaxWidth().height(1.dp).background(Line))
    }
}

// ---------------------------------------------------------------- Run

@Composable
private fun RunScreen(c: BoxController, modifier: Modifier) {
    val s = c.state
    ScrollPage(modifier) {
        Header("Run", s)
        Panel("Run a command", "Runs as root inside the system. There is no keyboard input once it starts.") {
            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                Secondary("System info", enabled = true, modifier = Modifier.weight(1f)) { c.useCommand(0) }
                Secondary("GPU packages", enabled = true, modifier = Modifier.weight(1f)) { c.useCommand(1) }
                Secondary("GPU check", enabled = true, modifier = Modifier.weight(1f)) { c.useCommand(2) }
            }
            OutlinedTextField(
                value = s.cmd, onValueChange = { s.cmd = it },
                label = { Text("Command") },
                textStyle = TextStyle(fontFamily = FontFamily.Monospace, fontSize = 14.sp),
                shape = RoundedCornerShape(12.dp), modifier = Modifier.fillMaxWidth(),
            )
            Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                Primary("Run", enabled = !s.busy, modifier = Modifier.weight(1f)) { c.runCommand() }
                Secondary("Run on screen", enabled = !s.busy, modifier = Modifier.weight(1f)) { c.runOnScreen() }
            }
        }
    }
}

// ---------------------------------------------------------------- Services

@Composable
private fun ServicesScreen(c: BoxController, modifier: Modifier) {
    val s = c.state
    LaunchedEffect(s.servicesOn) {
        while (true) { c.servicesRefresh(); kotlinx.coroutines.delay(2000) }
    }
    ScrollPage(modifier) {
        Header("Services", s)
        Panel("Supervisor", if (s.servicesOn) "Running. Android shows a notification while it is up." else "Stopped. Start it to run the services you enabled in Linux.") {
            Primary(if (s.servicesOn) "Stop all services" else "Start services", enabled = !s.busy, modifier = Modifier.fillMaxWidth()) { c.servicesToggle() }
        }
        if (s.servicesOn && s.services.isEmpty()) Text("No unit files found. Add some to /etc/systemd/system in the Linux system, then use `systemctl enable --now name`.", fontSize = 14.sp, color = Muted)
        for (u in s.services) {
            val up = u.active == "active"
            Row(Modifier.fillMaxWidth().padding(vertical = 6.dp), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                Box(Modifier.size(10.dp).clip(CircleShape).background(if (up) Ok else if (u.active == "failed") Color(0xFFC0392B) else Line))
                Column(Modifier.weight(1f)) {
                    Text(u.name, fontWeight = FontWeight.SemiBold, fontSize = 15.sp)
                    Text(listOf(u.active + " (" + u.sub + ")", u.description).filter { it.isNotBlank() }.joinToString(" · "), fontSize = 13.sp, color = Muted)
                }
                if (up) Secondary("Stop", enabled = true) { c.serviceAction("stop", u.name) } else Secondary("Start", enabled = true) { c.serviceAction("start", u.name) }
                if (up) Secondary("Restart", enabled = true) { c.serviceAction("restart", u.name) }
            }
        }
    }
}

// ---------------------------------------------------------------- Diagnostics

@Composable
private fun DiagnosticsScreen(c: BoxController, modifier: Modifier) {
    val s = c.state
    ScrollPage(modifier) {
        Header("Diagnostics", s)
        Panel("Device probes", "Benchmarks and verbose logging, for finding out why something fails.") {
            Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                Switch(checked = s.verbose, onCheckedChange = { s.verbose = it })
                Text("Verbose proot (-v 1): shows why it fails", style = MaterialTheme.typography.bodyMedium)
            }
            Secondary("Probe device", enabled = !s.busy, modifier = Modifier.fillMaxWidth()) { c.diagProbe() }
            Secondary("Seccomp trap speed", enabled = !s.busy, modifier = Modifier.fillMaxWidth()) { c.diagSeccomp() }
            Secondary("Benchmark proot syscalls", enabled = !s.busy, modifier = Modifier.fillMaxWidth()) { c.diagBench() }
            Secondary("Benchmark native vs proot", enabled = !s.busy, modifier = Modifier.fillMaxWidth()) { c.diagBenchNative() }
        }
    }
}

// ---------------------------------------------------------------- Output

@Composable
private fun Console(c: BoxController, modifier: Modifier) {
    val s = c.state
    val scroll = rememberScrollState()
    LaunchedEffect(s.log) { scroll.scrollTo(Int.MAX_VALUE) }
    Surface(modifier = modifier, shape = RoundedCornerShape(16.dp), color = Well, contentColor = Ink) {
        Column(Modifier.padding(16.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text("Output", Modifier.weight(1f), fontWeight = FontWeight.SemiBold)
                TextButton(onClick = { c.copyLog() }) { Text("Copy") }
                TextButton(onClick = { c.clearLog() }) { Text("Clear") }
            }
            SelectionContainer(Modifier.weight(1f).fillMaxWidth().verticalScroll(scroll)) {
                Text(
                    if (s.log.isEmpty()) "Output appears here." else s.log,
                    fontFamily = FontFamily.Monospace, fontSize = 12.sp, lineHeight = 17.sp,
                    color = if (s.log.isEmpty()) Muted else Ink,
                )
            }
        }
    }
}
