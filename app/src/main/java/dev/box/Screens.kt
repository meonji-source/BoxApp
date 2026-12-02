package dev.box

import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.CheckCircle
import androidx.compose.material.icons.filled.Home
import androidx.compose.material.icons.filled.Info
import androidx.compose.material.icons.filled.PlayArrow
import androidx.compose.material.icons.filled.Settings
import androidx.compose.material.icons.filled.Warning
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

class BoxState {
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

// ---------------------------------------------------------------- theme

private val BoxColors = darkColorScheme(
    primary = Color(0xFF7C9CFF),
    onPrimary = Color(0xFF0B1020),
    primaryContainer = Color(0xFF1E2536),
    onPrimaryContainer = Color(0xFFDCE4FF),
    secondaryContainer = Color(0xFF232836),
    onSecondaryContainer = Color(0xFFE8EAF0),
    background = Color(0xFF0F1115),
    onBackground = Color(0xFFE8EAF0),
    surface = Color(0xFF0F1115),
    onSurface = Color(0xFFE8EAF0),
    surfaceVariant = Color(0xFF171A21),
    onSurfaceVariant = Color(0xFF9AA3B2),
    outline = Color(0xFF262B36),
    outlineVariant = Color(0xFF262B36),
    error = Color(0xFFFF9C94),
)

private val Ok = Color(0xFF5FD39A)
private val Pending = Color(0xFFE5B567)

@Composable
fun BoxTheme(content: @Composable () -> Unit) {
    MaterialTheme(colorScheme = BoxColors, content = content)
}

// ---------------------------------------------------------------- building blocks

@Composable
private fun Panel(title: String? = null, subtitle: String? = null, content: @Composable ColumnScope.() -> Unit) {
    Surface(
        modifier = Modifier.fillMaxWidth(),
        shape = RoundedCornerShape(18.dp),
        color = MaterialTheme.colorScheme.surfaceVariant,
        contentColor = MaterialTheme.colorScheme.onSurface,
        border = BorderStroke(1.dp, MaterialTheme.colorScheme.outline),
    ) {
        Column(Modifier.padding(20.dp), verticalArrangement = Arrangement.spacedBy(12.dp)) {
            if (title != null) Text(title, style = MaterialTheme.typography.titleMedium, fontWeight = FontWeight.SemiBold)
            if (subtitle != null) Text(subtitle, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            content()
        }
    }
}

@Composable
private fun Primary(label: String, enabled: Boolean, modifier: Modifier = Modifier, onClick: () -> Unit) {
    Button(onClick = onClick, enabled = enabled, modifier = modifier.heightIn(min = 48.dp), shape = RoundedCornerShape(12.dp)) {
        Text(label, fontWeight = FontWeight.SemiBold)
    }
}

@Composable
private fun Secondary(label: String, enabled: Boolean, modifier: Modifier = Modifier, onClick: () -> Unit) {
    FilledTonalButton(onClick = onClick, enabled = enabled, modifier = modifier.heightIn(min = 48.dp), shape = RoundedCornerShape(12.dp)) {
        Text(label)
    }
}

@Composable
private fun Header(title: String, s: BoxState) {
    Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
        Text(title, style = MaterialTheme.typography.headlineMedium, fontWeight = FontWeight.Bold)
        Text(s.status, style = MaterialTheme.typography.bodyMedium, color = MaterialTheme.colorScheme.onSurfaceVariant)
        Box(Modifier.fillMaxWidth().padding(top = 8.dp).height(4.dp)) {
            if (s.busy) LinearProgressIndicator(Modifier.fillMaxWidth())
        }
    }
}


@Composable
private fun ScrollPage(modifier: Modifier, content: @Composable ColumnScope.() -> Unit) {
    Column(
        modifier.verticalScroll(rememberScrollState()).padding(24.dp),
        verticalArrangement = Arrangement.spacedBy(16.dp),
        content = content,
    )
}

// ---------------------------------------------------------------- app shell

private class NavTab(val label: String, val icon: androidx.compose.ui.graphics.vector.ImageVector)

private val tabs = listOf(
    NavTab("Home", Icons.Filled.Home),
    NavTab("Set up", Icons.Filled.Settings),
    NavTab("Run", Icons.Filled.PlayArrow),
    NavTab("Diagnostics", Icons.Filled.Info),
)

@Composable
fun BoxApp(c: BoxController) {
    var tab by rememberSaveable { mutableIntStateOf(0) }
    BoxWithConstraints(Modifier.fillMaxSize().background(MaterialTheme.colorScheme.background)) {
        val wide = maxWidth >= 720.dp
        if (wide) {
            Row(Modifier.fillMaxSize()) {
                NavigationRail(containerColor = MaterialTheme.colorScheme.background) {
                    Spacer(Modifier.height(12.dp))
                    tabs.forEachIndexed { i, t ->
                        NavigationRailItem(
                            selected = tab == i,
                            onClick = { tab = i },
                            icon = { Icon(t.icon, contentDescription = null) },
                            label = { Text(t.label) },
                        )
                    }
                }
                Page(c, tab, wide = true, modifier = Modifier.weight(1f).fillMaxHeight())
            }
        } else {
            Column(Modifier.fillMaxSize()) {
                Page(c, tab, wide = false, modifier = Modifier.weight(1f).fillMaxWidth())
                NavigationBar(containerColor = MaterialTheme.colorScheme.background) {
                    tabs.forEachIndexed { i, t ->
                        NavigationBarItem(
                            selected = tab == i,
                            onClick = { tab = i },
                            icon = { Icon(t.icon, contentDescription = null) },
                            label = { Text(t.label) },
                        )
                    }
                }
            }
        }
    }
}

@Composable
private fun Page(c: BoxController, tab: Int, wide: Boolean, modifier: Modifier) {
    if (tab == 0) {
        HomeScreen(c, wide, modifier)
    } else if (wide) {
        Row(modifier) {
            Section(c, tab, Modifier.weight(1f).fillMaxHeight())
            Console(c, Modifier.weight(1f).fillMaxHeight().padding(top = 24.dp, end = 24.dp, bottom = 24.dp))
        }
    } else {
        Column(modifier) {
            Section(c, tab, Modifier.weight(1f).fillMaxWidth())
            Console(c, Modifier.fillMaxWidth().height(230.dp).padding(start = 16.dp, end = 16.dp, bottom = 12.dp))
        }
    }
}

@Composable
private fun Section(c: BoxController, tab: Int, modifier: Modifier) {
    when (tab) {
        1 -> SetUpScreen(c, modifier)
        2 -> RunScreen(c, modifier)
        else -> DiagnosticsScreen(c, modifier)
    }
}

// ---------------------------------------------------------------- Home

private class Tile(val title: String, val sub: String, val onClick: () -> Unit)

@Composable
private fun HomeScreen(c: BoxController, wide: Boolean, modifier: Modifier) {
    val s = c.state
    val h = s.health
    ScrollPage(modifier) {
        Header("Home", s)
        Panel {
            Text("DESKTOP SESSION", style = MaterialTheme.typography.labelSmall, letterSpacing = 1.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
            Text("labwc desktop", style = MaterialTheme.typography.headlineSmall, fontWeight = FontWeight.Bold)
            Text(
                if (h.desktop) "Full screen with a foot terminal. Mouse and keyboard work."
                else "Not installed yet. Install it in Set up, step 3.",
                style = MaterialTheme.typography.bodyMedium,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
            Primary("Start desktop", enabled = !s.busy) { c.startDesktop() }
        }
        Tiles(
            listOf(
                Tile("Terminal", "foot, in a window") { c.show("foot") },
                Tile("Vulkan cube", "vkcube on the GPU") { c.show("MESA_VK_WSI_DEBUG=sw vkcube --wsi wayland") },
                Tile("OpenGL triangle", "Zink on Turnip") { c.showOpenGlTriangle() },
                Tile("Moving shapes", "weston-simple-shm") { c.show("weston-simple-shm") },
                Tile("Flower", "weston-flower") { c.show("weston-flower") },
                Tile("Input test", "weston-eventdemo") { c.show("stdbuf -oL weston-eventdemo") },
            ),
            cols = if (wide) 3 else 2,
        )
        Panel("System health") {
            HealthRow("Linux system", h.installed, if (h.name.isEmpty()) "Ready" else h.name, "Not installed")
            HealthRow("GPU driver", h.gpu, "Turnip installed", "Not installed (optional)")
            HealthRow("OpenGL add-on", h.mesa, "Mesa + Zink installed", "Not installed (optional)")
            HealthRow("Desktop packages", h.desktop, "labwc installed", "Not installed")
        }
    }
}

@Composable
private fun Tiles(items: List<Tile>, cols: Int) {
    Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
        items.chunked(cols).forEach { rowItems ->
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                rowItems.forEach { t -> TileCard(t, Modifier.weight(1f)) }
                repeat(cols - rowItems.size) { Spacer(Modifier.weight(1f)) }
            }
        }
    }
}

@Composable
private fun TileCard(t: Tile, modifier: Modifier) {
    val shape = RoundedCornerShape(16.dp)
    Surface(
        modifier = modifier.clip(shape).clickable(role = Role.Button, onClick = t.onClick),
        shape = shape,
        color = MaterialTheme.colorScheme.surfaceVariant,
        contentColor = MaterialTheme.colorScheme.onSurface,
        border = BorderStroke(1.dp, MaterialTheme.colorScheme.outline),
    ) {
        Column(Modifier.padding(16.dp).heightIn(min = 56.dp), verticalArrangement = Arrangement.spacedBy(4.dp)) {
            Text(t.title, style = MaterialTheme.typography.titleMedium, fontWeight = FontWeight.SemiBold)
            Text(t.sub, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
        }
    }
}

@Composable
private fun HealthRow(label: String, ok: Boolean, okText: String, noText: String) {
    Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(12.dp)) {
        Icon(
            if (ok) Icons.Filled.CheckCircle else Icons.Filled.Warning,
            contentDescription = if (ok) "Ready" else "Missing",
            tint = if (ok) Ok else Pending,
        )
        Column {
            Text(label, style = MaterialTheme.typography.bodyLarge, fontWeight = FontWeight.SemiBold)
            Text(if (ok) okText else noText, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
        }
    }
}

// ---------------------------------------------------------------- Set up

@Composable
private fun SetUpScreen(c: BoxController, modifier: Modifier) {
    val s = c.state
    ScrollPage(modifier) {
        Header("Set up", s)
        Panel("1  Linux system", "Pick a preset or paste your own link.") {
            Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                Secondary("Alpine (small)", enabled = true, modifier = Modifier.weight(1f)) { c.usePreset(true) }
                Secondary("Debian (for GPU)", enabled = true, modifier = Modifier.weight(1f)) { c.usePreset(false) }
            }
            OutlinedTextField(
                value = s.url,
                onValueChange = { s.url = it },
                label = { Text("Image URL (.tar.gz or .tar.xz, arm64)") },
                singleLine = true,
                shape = RoundedCornerShape(12.dp),
                modifier = Modifier.fillMaxWidth(),
            )
            Primary("Download and install", enabled = !s.busy) { c.installSystem() }
        }
        Panel("2  GPU driver (optional)", "Get the musl file for Alpine or the glibc file for Debian, then choose it here.") {
            Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                Secondary("Open download page", enabled = true, modifier = Modifier.weight(1f)) { c.openDriverPage() }
                Primary("Choose downloaded file", enabled = !s.busy, modifier = Modifier.weight(1f)) { c.pickAddon() }
            }
            Secondary("Test the GPU (Alpine, after GPU packages)", enabled = !s.busy, modifier = Modifier.fillMaxWidth()) { c.testGpu() }
            TextButton(onClick = { c.installAddonFromUrl() }, enabled = !s.busy) { Text("Install from the URL in step 1 instead") }
        }
        Panel("3  Desktop and demos", "Installed inside the Alpine system. Needs a network connection.") {
            Primary("Install desktop (labwc + terminal)", enabled = !s.busy, modifier = Modifier.fillMaxWidth()) { c.installDesktop() }
            Secondary("Install demo programs", enabled = !s.busy, modifier = Modifier.fillMaxWidth()) { c.installDemos() }
            Secondary("Install GPU demo (vkcube)", enabled = !s.busy, modifier = Modifier.fillMaxWidth()) { c.installGpuDemo() }
        }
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
                value = s.cmd,
                onValueChange = { s.cmd = it },
                label = { Text("Command") },
                textStyle = TextStyle(fontFamily = FontFamily.Monospace, fontSize = 14.sp),
                shape = RoundedCornerShape(12.dp),
                modifier = Modifier.fillMaxWidth(),
            )
            Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                Primary("Run", enabled = !s.busy, modifier = Modifier.weight(1f)) { c.runCommand() }
                Secondary("Run on screen", enabled = !s.busy, modifier = Modifier.weight(1f)) { c.runOnScreen() }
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
    Surface(
        modifier = modifier,
        shape = RoundedCornerShape(18.dp),
        color = Color(0xFF0B0D12),
        contentColor = Color(0xFFD7DEEA),
        border = BorderStroke(1.dp, MaterialTheme.colorScheme.outline),
    ) {
        Column(Modifier.padding(16.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text("Output", Modifier.weight(1f), fontWeight = FontWeight.SemiBold)
                TextButton(onClick = { c.copyLog() }) { Text("Copy") }
                TextButton(onClick = { c.clearLog() }) { Text("Clear") }
            }
            SelectionContainer(Modifier.weight(1f).fillMaxWidth().verticalScroll(scroll)) {
                Text(
                    if (s.log.isEmpty()) "Output appears here." else s.log,
                    fontFamily = FontFamily.Monospace,
                    fontSize = 12.sp,
                    lineHeight = 17.sp,
                    color = if (s.log.isEmpty()) MaterialTheme.colorScheme.onSurfaceVariant else Color(0xFFD7DEEA),
                )
            }
        }
    }
}
