package dev.box

import androidx.activity.compose.BackHandler
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.ExperimentalTextApi
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.Font
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontVariation
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

// ---------------------------------------------------------------- state and what the screens can ask for

data class Health(
    val system: Boolean = false,
    val name: String = "",
    val alpine: Boolean = false,
    val desktop: Boolean = false,
    val turnip: Part = Part(),
    val zink: Part = Part(),
    /** Version label of the copy shipped in the APK; null when this build has none. */
    val bundledTurnip: String? = null,
    val bundledZink: String? = null,
) {
    fun part(d: Driver) = if (d == Driver.TURNIP) turnip else zink
    fun bundled(d: Driver) = if (d == Driver.TURNIP) bundledTurnip else bundledZink
}

data class Svc(val name: String, val active: String, val sub: String, val description: String)

class BoxState {
    var services by mutableStateOf(emptyList<Svc>())
    var servicesOn by mutableStateOf(false)
    var log by mutableStateOf("")
    var busy by mutableStateOf(false)
    var status by mutableStateOf("")
    var step by mutableStateOf("")
    var progress by mutableFloatStateOf(-1f)   // -1: no known end
    var health by mutableStateOf(Health())
    var url by mutableStateOf("")
    var driverUrl by mutableStateOf("")
    var cmd by mutableStateOf("uname -a; id; ls /")
    var verbose by mutableStateOf(false)
}

interface BoxController {
    val state: BoxState
    val reduceMotion: Boolean
    fun usePreset(alpine: Boolean)
    fun installEverything()
    fun installSystem()
    fun installDesktop()
    fun installBundled(d: Driver)
    fun pickDriver(d: Driver)
    fun installDriverFromUrl(d: Driver)
    fun openDriverPage()
    fun testGpu()
    fun show(command: String, fullscreen: Boolean = false)
    fun showOpenGlTriangle()
    fun startDesktop()
    fun servicesToggle()
    fun servicesRefresh()
    fun serviceAction(verb: String, name: String)
    fun useCommand(kind: Int)
    fun runCommand()
    fun runOnScreen()
    fun diagProbe()
    fun diagEgl()
    fun diagAndroidVulkan()
    fun diagZeroCopy()
    fun diagSeccomp()
    fun diagBench()
    fun diagBenchNative()
    fun copyLog()
    fun clearLog()
}

// ---------------------------------------------------------------- theme: the logo's palette

private val Ink = Color(0xFF14161A)
private val Muted = Color(0xFF4A5058)
private val Paper = Color(0xFFF6F5F1)
private val Line = Color(0xFFDDE3DC)
private val Edge = Color(0xFFBFC5BD)
private val Deep = Color(0xFF0B4F4A)
private val Teal = Color(0xFF19A58B)
private val Mint = Color(0xFFA8F0DC)
private val Night = Color(0xFF0E1A1A)
private val NightRaised = Color(0xFF12302C)
private val NightText = Color(0xFFB5C7C1)
private val Grey = Color(0xFF7A817B)

@OptIn(ExperimentalTextApi::class)
private val Grotesk = FontFamily(
    Font(R.font.space_grotesk, FontWeight.Normal, variationSettings = FontVariation.Settings(FontVariation.weight(400))),
    Font(R.font.space_grotesk, FontWeight.Medium, variationSettings = FontVariation.Settings(FontVariation.weight(500))),
    Font(R.font.space_grotesk, FontWeight.SemiBold, variationSettings = FontVariation.Settings(FontVariation.weight(600))),
    Font(R.font.space_grotesk, FontWeight.Bold, variationSettings = FontVariation.Settings(FontVariation.weight(700))),
)

private fun Typography.withFont(f: FontFamily) = copy(
    displayLarge = displayLarge.copy(fontFamily = f), displayMedium = displayMedium.copy(fontFamily = f),
    displaySmall = displaySmall.copy(fontFamily = f), headlineLarge = headlineLarge.copy(fontFamily = f),
    headlineMedium = headlineMedium.copy(fontFamily = f), headlineSmall = headlineSmall.copy(fontFamily = f),
    titleLarge = titleLarge.copy(fontFamily = f), titleMedium = titleMedium.copy(fontFamily = f),
    titleSmall = titleSmall.copy(fontFamily = f), bodyLarge = bodyLarge.copy(fontFamily = f),
    bodyMedium = bodyMedium.copy(fontFamily = f), bodySmall = bodySmall.copy(fontFamily = f),
    labelLarge = labelLarge.copy(fontFamily = f), labelMedium = labelMedium.copy(fontFamily = f),
    labelSmall = labelSmall.copy(fontFamily = f),
)

private val BoxColors = lightColorScheme(
    primary = Deep, onPrimary = Paper,
    primaryContainer = Line, onPrimaryContainer = Ink,
    secondaryContainer = Line, onSecondaryContainer = Ink,
    background = Paper, onBackground = Ink,
    surface = Paper, onSurface = Ink,
    surfaceVariant = Line, onSurfaceVariant = Muted,
    outline = Edge, outlineVariant = Line,
    error = Color(0xFFB3261E),
)

@Composable
fun BoxTheme(content: @Composable () -> Unit) {
    MaterialTheme(colorScheme = BoxColors, typography = Typography().withFont(Grotesk), content = content)
}

// ---------------------------------------------------------------- building blocks

/** The logo mark: three faces of an isometric cube. */
@Composable
private fun LogoMark(height: Dp) {
    Canvas(Modifier.size(width = height * 0.8625f, height = height)) {
        val k = size.height / 160f
        fun DrawScope.face(color: Color, vararg p: Float) {
            val path = Path()
            for (i in 0 until p.size / 2) {
                val x = (p[i * 2] - 31f) * k
                val y = (p[i * 2 + 1] - 20f) * k
                if (i == 0) path.moveTo(x, y) else path.lineTo(x, y)
            }
            path.close()
            drawPath(path, color)
        }
        face(Mint, 100f, 20f, 169f, 60f, 100f, 100f, 31f, 60f)
        face(Deep, 31f, 60f, 100f, 100f, 100f, 180f, 31f, 140f)
        face(Teal, 100f, 100f, 169f, 60f, 169f, 140f, 100f, 180f)
    }
}

@Composable
private fun Primary(label: String, enabled: Boolean = true, modifier: Modifier = Modifier, onClick: () -> Unit) {
    Button(
        onClick = onClick, enabled = enabled, shape = RoundedCornerShape(50),
        contentPadding = PaddingValues(horizontal = 30.dp),
        modifier = modifier.heightIn(min = 54.dp),
    ) { Text(label, fontSize = 17.sp, fontWeight = FontWeight.Bold) }
}

@Composable
private fun Secondary(label: String, enabled: Boolean = true, modifier: Modifier = Modifier, onClick: () -> Unit) {
    OutlinedButton(
        onClick = onClick, enabled = enabled, shape = RoundedCornerShape(50),
        border = BorderStroke(1.dp, Edge), colors = ButtonDefaults.outlinedButtonColors(contentColor = Ink),
        contentPadding = PaddingValues(horizontal = 18.dp),
        modifier = modifier.heightIn(min = 44.dp),
    ) { Text(label, fontSize = 15.sp) }
}

private enum class PillKind { Installed, Ready, Missing }

@Composable
private fun Pill(kind: PillKind) {
    val label = when (kind) { PillKind.Installed -> "Installed"; PillKind.Ready -> "Ready"; PillKind.Missing -> "Not installed" }
    val base = Modifier.clip(RoundedCornerShape(50))
    val m = when (kind) {
        PillKind.Installed -> base.background(Deep)
        PillKind.Ready -> base.border(BorderStroke(1.5.dp, Deep), RoundedCornerShape(50))
        PillKind.Missing -> base.border(BorderStroke(1.5.dp, Grey), RoundedCornerShape(50))
    }
    val color = when (kind) { PillKind.Installed -> Mint; PillKind.Ready -> Deep; PillKind.Missing -> Muted }
    Text(label, modifier = m.padding(horizontal = 12.dp, vertical = 5.dp), color = color, fontSize = 13.sp, fontWeight = FontWeight.Bold)
}

@Composable
private fun SectionLabel(text: String) {
    Text(text.uppercase(), fontSize = 13.sp, fontWeight = FontWeight.Bold, letterSpacing = 1.sp, color = Muted)
}

/** Two blocks side by side on wide screens, stacked on phones. */
@Composable
private fun Two(wide: Boolean, a: @Composable (Modifier) -> Unit, b: @Composable (Modifier) -> Unit) {
    if (wide) Row(Modifier.fillMaxWidth().height(IntrinsicSize.Max), horizontalArrangement = Arrangement.spacedBy(16.dp)) {
        a(Modifier.weight(1f).fillMaxHeight()); b(Modifier.weight(1f).fillMaxHeight())
    } else Column(verticalArrangement = Arrangement.spacedBy(12.dp)) { a(Modifier.fillMaxWidth()); b(Modifier.fillMaxWidth()) }
}

@Composable
private fun ComponentCard(
    name: String, kind: PillKind, sub: String, detail: String, action: String, actionEnabled: Boolean,
    modifier: Modifier = Modifier, onCard: (() -> Unit)? = null, onAction: () -> Unit,
) {
    val m = if (onCard != null) modifier.clickable(role = Role.Button, onClick = onCard) else modifier
    Surface(m, shape = RoundedCornerShape(20.dp), color = Color.White, border = BorderStroke(1.dp, Line)) {
        Column(Modifier.padding(20.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text(name, Modifier.weight(1f), fontSize = 21.sp, fontWeight = FontWeight.Bold)
                Pill(kind)
            }
            Text(sub, fontSize = 14.sp, color = Muted)
            Text(detail, fontSize = 13.sp, fontFamily = FontFamily.Monospace, color = Deep, modifier = Modifier.padding(top = 4.dp, bottom = 8.dp))
            Spacer(Modifier.weight(1f, fill = false))
            Secondary(action, enabled = actionEnabled, onClick = onAction)
        }
    }
}

@Composable
private fun ScrollPage(modifier: Modifier, content: @Composable ColumnScope.() -> Unit) {
    Column(
        modifier.verticalScroll(rememberScrollState()).padding(horizontal = 24.dp, vertical = 28.dp),
        verticalArrangement = Arrangement.spacedBy(20.dp), content = content,
    )
}

@Composable
private fun Title(text: String, sub: String) {
    Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
        Text(text, fontSize = 44.sp, lineHeight = 48.sp, fontWeight = FontWeight.Bold, letterSpacing = (-1.5).sp)
        if (sub.isNotEmpty()) Text(sub, fontSize = 16.sp, color = Muted)
    }
}

private fun sourceLabel(s: String) = when (s) { "bundled" -> "bundled"; "file" -> "from file"; "link" -> "from link"; else -> "source unknown" }
private fun versionLabel(v: String) = v.ifEmpty { "custom build" }
private fun bundledLabel(v: String) = v.ifEmpty { "build" }

// ---------------------------------------------------------------- app shell: side rail on tablets, bottom bar on phones

private val tabLabels = listOf("Home", "Tools", "Services")

@Composable
fun BoxApp(c: BoxController) {
    var tab by rememberSaveable { mutableIntStateOf(0) }
    var detail by rememberSaveable { mutableStateOf<String?>(null) }
    var booting by remember { mutableStateOf(false) }
    BackHandler(booting) { booting = false }
    BackHandler(!booting && detail != null) { detail = null }
    val start: () -> Unit = { if (c.reduceMotion) { c.startDesktop() } else { booting = true } }
    BoxWithConstraints(Modifier.fillMaxSize().background(Paper)) {
        val wide = maxWidth >= 720.dp
        val select: (Int) -> Unit = { i -> tab = i; detail = null }
        if (wide) {
            Row(Modifier.fillMaxSize()) {
                Rail(tab, select)
                Page(c, tab, detail, true, { detail = it }, start, { select(it) }, Modifier.weight(1f).fillMaxHeight())
            }
        } else {
            Column(Modifier.fillMaxSize()) {
                Page(c, tab, detail, false, { detail = it }, start, { select(it) }, Modifier.weight(1f).fillMaxWidth())
                BottomBar(tab, select)
            }
        }
        if (booting) BootAnimation(onDone = { booting = false; c.startDesktop() }, modifier = Modifier.fillMaxSize())
    }
}

@Composable
private fun Rail(tab: Int, onTab: (Int) -> Unit) {
    Column(Modifier.width(200.dp).fillMaxHeight().background(Night).padding(horizontal = 18.dp, vertical = 28.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
        Row(Modifier.padding(start = 8.dp, bottom = 24.dp), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(10.dp)) {
            LogoMark(36.dp)
            Text("Box", color = Color(0xFFE9F5F1), fontSize = 24.sp, fontWeight = FontWeight.Bold)
        }
        tabLabels.forEachIndexed { i, label ->
            val on = tab == i
            Text(
                label, color = if (on) Mint else NightText, fontSize = 16.sp, fontWeight = if (on) FontWeight.Bold else FontWeight.Normal,
                modifier = Modifier.fillMaxWidth().clip(RoundedCornerShape(12.dp)).background(if (on) NightRaised else Color.Transparent)
                    .clickable(role = Role.Tab) { onTab(i) }.padding(horizontal = 14.dp, vertical = 12.dp),
            )
        }
    }
}

@Composable
private fun BottomBar(tab: Int, onTab: (Int) -> Unit) {
    Row(Modifier.fillMaxWidth().height(64.dp).background(Night)) {
        tabLabels.forEachIndexed { i, label ->
            val on = tab == i
            Box(Modifier.weight(1f).fillMaxHeight().clickable(role = Role.Tab) { onTab(i) }, contentAlignment = Alignment.Center) {
                if (on) Box(Modifier.align(Alignment.TopCenter).fillMaxWidth().height(3.dp).background(Teal))
                Text(label, fontSize = 14.sp, fontWeight = if (on) FontWeight.Bold else FontWeight.Normal, color = if (on) Mint else NightText)
            }
        }
    }
}

@Composable
private fun Page(
    c: BoxController, tab: Int, detail: String?, wide: Boolean, onDetail: (String?) -> Unit,
    start: () -> Unit, onTab: (Int) -> Unit, modifier: Modifier,
) {
    val d = Driver.of(detail)
    if (tab == 0 && d != null) DriverScreen(c, d, wide, { onDetail(null) }, modifier)
    else if (tab == 0) HomeScreen(c, wide, { onDetail(it.key) }, start, onTab, modifier)
    else if (wide) Row(modifier) {
        Section(c, tab, true, Modifier.weight(1f).fillMaxHeight())
        Console(c, Modifier.weight(1f).fillMaxHeight().padding(top = 28.dp, end = 24.dp, bottom = 24.dp))
    } else Column(modifier) {
        Section(c, tab, false, Modifier.weight(1f).fillMaxWidth())
        Console(c, Modifier.fillMaxWidth().height(200.dp).padding(start = 16.dp, end = 16.dp, bottom = 12.dp))
    }
}

@Composable
private fun Section(c: BoxController, tab: Int, wide: Boolean, modifier: Modifier) {
    if (tab == 2) ServicesScreen(c, modifier) else ToolsScreen(c, wide, modifier)
}

// ---------------------------------------------------------------- Services: the supervisor and its units

@Composable
private fun ServicesScreen(c: BoxController, modifier: Modifier) {
    val s = c.state
    LaunchedEffect(Unit) {
        while (true) { c.servicesRefresh(); kotlinx.coroutines.delay(2000) }
    }
    ScrollPage(modifier) {
        Title("Services", if (s.servicesOn) "Running" else "Stopped")
        Text(
            if (s.servicesOn) "The supervisor is running. Android shows a notification while it is up."
            else "Start it to run the services you enabled in Linux. Unit files go in /etc/systemd/system.",
            fontSize = 14.sp, color = Muted,
        )
        Primary(if (s.servicesOn) "Stop all services" else "Start services", enabled = !s.busy, modifier = Modifier.fillMaxWidth()) { c.servicesToggle() }
        if (s.servicesOn && s.services.isEmpty()) Text("No unit files found yet. Add one, then run systemctl enable name.", fontSize = 14.sp, color = Muted)
        for (u in s.services) {
            val up = u.active == "active"
            Surface(Modifier.fillMaxWidth(), shape = RoundedCornerShape(16.dp), color = Color.White, border = BorderStroke(1.dp, Line)) {
                Row(Modifier.padding(16.dp), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                    Box(Modifier.size(10.dp).clip(CircleShape).background(if (up) Teal else if (u.active == "failed") Color(0xFFC0392B) else Edge))
                    Column(Modifier.weight(1f)) {
                        Text(u.name, fontSize = 16.sp, fontWeight = FontWeight.Bold)
                        Text(listOf("${u.active} (${u.sub})", u.description).filter { it.isNotBlank() }.joinToString(" · "), fontSize = 13.sp, color = Muted)
                    }
                    if (up) Secondary("Restart") { c.serviceAction("restart", u.name) }
                    if (up) Secondary("Stop") { c.serviceAction("stop", u.name) } else Secondary("Start") { c.serviceAction("start", u.name) }
                }
            }
        }
    }
}

// ---------------------------------------------------------------- Home: what is installed, and the one next action

@Composable
private fun HomeScreen(c: BoxController, wide: Boolean, onDriver: (Driver) -> Unit, start: () -> Unit, onTab: (Int) -> Unit, modifier: Modifier) {
    val s = c.state
    val h = s.health
    val count = listOf(h.system, h.desktop, h.turnip.installed, h.zink.installed).count { it }
    val ready = h.system && h.desktop
    val all = count == 4
    val bundledHere = h.bundledTurnip != null || h.bundledZink != null
    val title = if (ready) "Desktop ready" else "Set up Box"
    val sub = when {
        s.busy -> s.status
        all -> "4 of 4 components installed"
        ready -> "$count of 4 components installed. The GPU drivers are optional."
        bundledHere -> "The GPU drivers are already in the app. Only the Linux system needs a download."
        else -> "Install the Linux system first, then the desktop."
    }
    ScrollPage(modifier) {
        if (wide) Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(16.dp)) {
            Box(Modifier.weight(1f)) { Title(title, sub) }
            HomeButtons(c, ready, all, start)
        } else {
            Title(title, sub)
            Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) { HomeButtons(c, ready, all, start) }
        }
        if (s.busy || s.progress >= 0f) {
            Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                if (s.step.isNotEmpty()) Text(s.step, fontSize = 14.sp, fontWeight = FontWeight.Bold)
                if (s.busy) {
                    if (s.progress >= 0f) LinearProgressIndicator(progress = { s.progress }, Modifier.fillMaxWidth(), color = Teal, trackColor = Line)
                    else LinearProgressIndicator(Modifier.fillMaxWidth(), color = Teal, trackColor = Line)
                }
                val tail = s.log.trimEnd().lines().takeLast(3).joinToString("\n")
                if (tail.isNotEmpty()) Text(
                    tail, fontFamily = FontFamily.Monospace, fontSize = 12.sp, lineHeight = 17.sp, color = Mint,
                    modifier = Modifier.fillMaxWidth().clip(RoundedCornerShape(12.dp)).background(Night).padding(14.dp),
                )
                if (s.log.isNotEmpty()) TextButton(onClick = { onTab(1) }) { Text("Full output", color = Deep, fontWeight = FontWeight.Bold) }
            }
        }
        SectionLabel("Linux")
        Two(wide, { m ->
            ComponentCard(
                "System", if (h.system) PillKind.Installed else PillKind.Missing, "Alpine Linux",
                if (h.system) h.name.ifEmpty { "installed" } else "Alpine 3.22 · needs Wi-Fi",
                if (h.system) "Replace" else "Install", !s.busy, m, onAction = { c.installSystem() },
            )
        }, { m ->
            ComponentCard(
                "Desktop", if (h.desktop) PillKind.Installed else if (h.system) PillKind.Ready else PillKind.Missing,
                "labwc, foot, fonts",
                if (h.desktop) "installed with apk" else if (h.system) "ready to install" else "installs after the system",
                if (h.desktop) "Reinstall" else "Install", !s.busy && h.system, m, onAction = { c.installDesktop() },
            )
        })
        SectionLabel("GPU drivers")
        Two(wide, { m -> DriverCard(c, h, Driver.TURNIP, m, onDriver) }, { m -> DriverCard(c, h, Driver.ZINK, m, onDriver) })
    }
}

@Composable
private fun HomeButtons(c: BoxController, ready: Boolean, all: Boolean, start: () -> Unit) {
    val busy = c.state.busy
    if (ready) {
        Primary("Start desktop", enabled = !busy, onClick = start)
        if (!all) Secondary("Install remaining", enabled = !busy, onClick = { c.installEverything() })
    } else {
        Primary("Install everything", enabled = !busy, onClick = { c.installEverything() })
    }
}

@Composable
private fun DriverCard(c: BoxController, h: Health, d: Driver, modifier: Modifier, onDriver: (Driver) -> Unit) {
    val p = h.part(d)
    val b = h.bundled(d)
    val busy = c.state.busy
    val kind = if (p.installed) PillKind.Installed else if (b != null && h.system) PillKind.Ready else PillKind.Missing
    val detail = if (p.installed) "${versionLabel(p.version)} · ${sourceLabel(p.source)}"
        else if (b != null) "${bundledLabel(b)} · bundled, no download" else "not in this build"
    val install = !p.installed && b != null && h.system
    ComponentCard(
        d.title, kind, d.subtitle, detail,
        if (p.installed) "Update" else if (install) "Install now" else "Details", !busy || !install, modifier,
        onCard = { onDriver(d) },
        onAction = { if (install) c.installBundled(d) else onDriver(d) },
    )
}

// ---------------------------------------------------------------- one GPU driver: what is installed, and where to update it from

@Composable
private fun DriverScreen(c: BoxController, d: Driver, wide: Boolean, onBack: () -> Unit, modifier: Modifier) {
    val s = c.state
    val h = s.health
    val p = h.part(d)
    val b = h.bundled(d)
    ScrollPage(modifier) {
        TextButton(onClick = onBack, contentPadding = PaddingValues(0.dp)) { Text("← Home", color = Deep, fontWeight = FontWeight.Bold, fontSize = 15.sp) }
        Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(14.dp)) {
            Text(d.title, fontSize = 44.sp, fontWeight = FontWeight.Bold, letterSpacing = (-1.5).sp)
            Pill(if (p.installed) PillKind.Installed else PillKind.Missing)
        }
        Text(d.subtitle, fontSize = 16.sp, color = Muted)
        if (s.busy) Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
            Text(s.status, fontSize = 14.sp, fontWeight = FontWeight.Bold)
            LinearProgressIndicator(Modifier.fillMaxWidth(), color = Teal, trackColor = Line)
        }
        Two(wide, { m ->
            Surface(m, shape = RoundedCornerShape(20.dp), color = Color.White, border = BorderStroke(1.dp, Line)) {
                Column(Modifier.padding(20.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    SectionLabel("Installed now")
                    Text(if (p.installed) versionLabel(p.version) else "Nothing installed", fontSize = 18.sp, fontFamily = FontFamily.Monospace, color = Deep)
                    if (p.installed) Text("Source: ${sourceLabel(p.source)}", fontSize = 14.sp, color = Muted)
                    Divider(Modifier.padding(vertical = 6.dp), color = Line)
                    SectionLabel("Bundled copy")
                    Text(if (b != null) bundledLabel(b) else "Not in this build", fontSize = 18.sp, fontFamily = FontFamily.Monospace, color = Deep)
                    if (b != null && p.installed) Text(
                        if (p.source == "bundled" && p.version == b) "Same as installed" else "Different from installed",
                        fontSize = 14.sp, color = Muted,
                    )
                    Spacer(Modifier.weight(1f, fill = false))
                    Secondary(if (p.installed) "Reinstall bundled" else "Install bundled", enabled = !s.busy && b != null && h.system) { c.installBundled(d) }
                }
            }
        }, { m ->
            Column(m, verticalArrangement = Arrangement.spacedBy(10.dp)) {
                SectionLabel("Update from")
                OptionRow("Downloaded file", "Pick a .tar.gz from this device", !s.busy && h.system) { c.pickDriver(d) }
                OptionRow("Download page", "Open the latest build in the browser", true) { c.openDriverPage() }
                OutlinedTextField(
                    value = s.driverUrl, onValueChange = { s.driverUrl = it }, label = { Text("Link to an archive") },
                    singleLine = true, shape = RoundedCornerShape(14.dp), modifier = Modifier.fillMaxWidth(),
                )
                Secondary("Install from link", enabled = !s.busy && h.system && s.driverUrl.isNotBlank()) { c.installDriverFromUrl(d) }
                Text("An update replaces only ${d.title}. The other driver and the system stay as they are.", fontSize = 14.sp, color = Muted)
            }
        })
    }
}

@Composable
private fun OptionRow(title: String, sub: String, enabled: Boolean, onClick: () -> Unit) {
    Surface(
        Modifier.fillMaxWidth().clickable(enabled = enabled, role = Role.Button, onClick = onClick),
        shape = RoundedCornerShape(16.dp), color = Color.White, border = BorderStroke(1.dp, Edge),
    ) {
        Column(Modifier.padding(horizontal = 18.dp, vertical = 14.dp)) {
            Text(title, fontSize = 17.sp, fontWeight = FontWeight.Bold, color = if (enabled) Ink else Grey)
            Text(sub, fontSize = 14.sp, color = Muted)
        }
    }
}

// ---------------------------------------------------------------- Tools: commands, demos, diagnostics, other systems

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun ToolsScreen(c: BoxController, wide: Boolean, modifier: Modifier) {
    val s = c.state
    var diag by rememberSaveable { mutableStateOf(false) }
    var adv by rememberSaveable { mutableStateOf(false) }
    ScrollPage(modifier) {
        Title("Tools", s.status)
        if (s.busy) LinearProgressIndicator(Modifier.fillMaxWidth(), color = Teal, trackColor = Line)
        Text("Run a command", fontSize = 18.sp, fontWeight = FontWeight.Bold)
        Text("Runs as root inside the system. There is no keyboard input once it starts.", fontSize = 14.sp, color = Muted)
        FlowRow(horizontalArrangement = Arrangement.spacedBy(10.dp), verticalArrangement = Arrangement.spacedBy(10.dp)) {
            Secondary("System info") { c.useCommand(0) }
            Secondary("GPU check") { c.useCommand(2) }
        }
        OutlinedTextField(
            value = s.cmd, onValueChange = { s.cmd = it }, label = { Text("Command") },
            textStyle = TextStyle(fontFamily = FontFamily.Monospace, fontSize = 14.sp),
            shape = RoundedCornerShape(14.dp), modifier = Modifier.fillMaxWidth(),
        )
        Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
            Primary("Run", enabled = !s.busy, modifier = Modifier.weight(1f)) { c.runCommand() }
            Secondary("Run on screen", enabled = !s.busy, modifier = Modifier.weight(1f).heightIn(min = 54.dp)) { c.runOnScreen() }
        }
        Divider(color = Line)
        Text("Demos", fontSize = 18.sp, fontWeight = FontWeight.Bold)
        FlowRow(horizontalArrangement = Arrangement.spacedBy(10.dp), verticalArrangement = Arrangement.spacedBy(10.dp)) {
            Secondary("Terminal") { c.show("foot") }
            Secondary("Vulkan cube") { c.show("MESA_VK_WSI_DEBUG=sw vkcube --wsi wayland") }
            Secondary("OpenGL triangle") { c.showOpenGlTriangle() }
            Secondary("Moving shapes") { c.show("weston-simple-shm") }
            Secondary("Flower") { c.show("weston-flower") }
            Secondary("Input test") { c.show("stdbuf -oL weston-eventdemo") }
        }
        Secondary("Test the GPU (Vulkan and OpenGL)", enabled = !s.busy) { c.testGpu() }
        Divider(color = Line)
        Fold("Diagnostics", "probes and benchmarks", diag) { diag = !diag }
        if (diag) {
            Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                Switch(checked = s.verbose, onCheckedChange = { s.verbose = it })
                Text("Verbose proot (-v 1): shows why it fails", fontSize = 14.sp)
            }
            Secondary("Probe device", enabled = !s.busy, modifier = Modifier.fillMaxWidth()) { c.diagProbe() }
            Secondary("Android EGL extensions (dma-buf)", enabled = !s.busy, modifier = Modifier.fillMaxWidth()) { c.diagEgl() }
            Secondary("Android Vulkan extensions (dma-buf)", enabled = !s.busy, modifier = Modifier.fillMaxWidth()) { c.diagAndroidVulkan() }
            Secondary("Zero-copy buffer test", enabled = !s.busy, modifier = Modifier.fillMaxWidth()) { c.diagZeroCopy() }
            Secondary("Seccomp trap speed", enabled = !s.busy, modifier = Modifier.fillMaxWidth()) { c.diagSeccomp() }
            Secondary("Benchmark proot syscalls", enabled = !s.busy, modifier = Modifier.fillMaxWidth()) { c.diagBench() }
            Secondary("Benchmark native vs proot", enabled = !s.busy, modifier = Modifier.fillMaxWidth()) { c.diagBenchNative() }
        }
        Fold("Advanced", "another system or your own image", adv) { adv = !adv }
        if (adv) {
            Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                Secondary("Alpine 3.22", modifier = Modifier.weight(1f)) { c.usePreset(true) }
                Secondary("Debian (untested)", modifier = Modifier.weight(1f)) { c.usePreset(false) }
            }
            OutlinedTextField(
                value = s.url, onValueChange = { s.url = it }, label = { Text("Image URL (.tar.gz or .tar.xz, arm64)") },
                singleLine = true, shape = RoundedCornerShape(14.dp), modifier = Modifier.fillMaxWidth(),
            )
            Primary("Download and install", enabled = !s.busy) { c.installSystem() }
            Text("Installing a system replaces the current one. Desktop and drivers are installed again afterwards with Install everything on Home.", fontSize = 14.sp, color = Muted)
        }
    }
}

@Composable
private fun Fold(title: String, sub: String, open: Boolean, onToggle: () -> Unit) {
    Row(Modifier.fillMaxWidth().clickable(role = Role.Button, onClick = onToggle).padding(vertical = 10.dp), verticalAlignment = Alignment.CenterVertically) {
        Text(title, fontSize = 18.sp, fontWeight = FontWeight.Bold)
        Text("  $sub", Modifier.weight(1f), fontSize = 14.sp, color = Muted)
        Text(if (open) "Hide" else "Show", fontSize = 14.sp, fontWeight = FontWeight.Bold, color = Deep)
    }
}

// ---------------------------------------------------------------- Output

@Composable
private fun Console(c: BoxController, modifier: Modifier) {
    val s = c.state
    val scroll = rememberScrollState()
    LaunchedEffect(s.log) { scroll.scrollTo(Int.MAX_VALUE) }
    Surface(modifier = modifier, shape = RoundedCornerShape(24.dp), color = Night) {
        Column(Modifier.padding(20.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text("Output", Modifier.weight(1f), color = Color(0xFFE9F5F1), fontWeight = FontWeight.Bold)
                TextButton(onClick = { c.copyLog() }) { Text("Copy", color = Mint) }
                TextButton(onClick = { c.clearLog() }) { Text("Clear", color = Mint) }
            }
            SelectionContainer(Modifier.weight(1f).fillMaxWidth().verticalScroll(scroll)) {
                Text(
                    if (s.log.isEmpty()) "Output appears here." else s.log,
                    fontFamily = FontFamily.Monospace, fontSize = 12.sp, lineHeight = 17.sp,
                    color = if (s.log.isEmpty()) NightText else Mint,
                )
            }
        }
    }
}
