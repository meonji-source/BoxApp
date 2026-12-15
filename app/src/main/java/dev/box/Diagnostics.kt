package dev.box

import androidx.activity.compose.BackHandler
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.horizontalScroll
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
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

// System Diagnostics: what a PC's diagnostics tool offers (system information, component tests, the graphics
// drivers, a test log). It is its own screen, reached from Setup > Recovery; Back returns there.

private val DgPage = Color(0xFFF1F4F4)
private val DgSide = Color(0xFFE2E9E8)
private val DgCard = Color(0xFFFFFFFF)
private val DgInk = Color(0xFF14201F)
private val DgMuted = Color(0xFF55625F)
private val DgRule = Color(0xFFD3DCDA)
private val DgTeal = Color(0xFF0B4F4A)
private val DgMint = Color(0xFFA8F0DC)
private val DgGood = Color(0xFF1E7F4F)
private val DgBad = Color(0xFFB3261E)
private val DgConsole = Color(0xFF0E1A1A)

private enum class Page(val title: String) {
    INFO("System Information"), CPU("Processor and Memory"), GFX("Graphics"),
    DRIVERS("Graphics Drivers"), INPUT("Input"), LOG("Test Log"),
}

@Composable
fun DiagnosticsScreen(c: BoxController) {
    val s = c.state
    var page by rememberSaveable { mutableStateOf(Page.INFO) }
    BackHandler { c.go(Screen.SETUP) }
    LaunchedEffect(Unit) { c.refreshInfo() }
    MaterialTheme(colorScheme = lightColorScheme(primary = DgTeal, onPrimary = Color.White, background = DgPage, surface = DgCard, onSurface = DgInk)) {
        Column(Modifier.fillMaxSize().background(DgPage)) {
            Row(
                Modifier.fillMaxWidth().background(DgTeal).padding(horizontal = 16.dp, vertical = 10.dp),
                verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(12.dp),
            ) {
                LogoMark(26.dp)
                Text("System Diagnostics", color = Color.White, fontSize = 20.sp, fontWeight = FontWeight.SemiBold, modifier = Modifier.weight(1f))
                Text(
                    "Exit", color = DgTeal, fontWeight = FontWeight.SemiBold,
                    modifier = Modifier.background(DgMint, RoundedCornerShape(50)).clickable { c.go(Screen.SETUP) }.padding(horizontal = 18.dp, vertical = 8.dp),
                )
            }
            BoxWithConstraints(Modifier.weight(1f).fillMaxWidth()) {
                val wide = maxWidth >= 720.dp
                if (wide) Row(Modifier.fillMaxSize()) {
                    Column(Modifier.width(240.dp).fillMaxHeight().background(DgSide).padding(10.dp), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                        for (p in Page.values()) MenuItem(p.title, p == page) { page = p }
                    }
                    Content(c, page, Modifier.weight(1f).fillMaxHeight())
                } else Column(Modifier.fillMaxSize()) {
                    Row(Modifier.fillMaxWidth().background(DgSide).horizontalScroll(rememberScrollState()).padding(8.dp), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                        for (p in Page.values()) MenuItem(p.title, p == page) { page = p }
                    }
                    Content(c, page, Modifier.weight(1f).fillMaxWidth())
                }
            }
            if (s.busy) Column(Modifier.fillMaxWidth().background(DgCard).padding(horizontal = 16.dp, vertical = 8.dp)) {
                Text(s.status, fontSize = 13.sp, color = DgMuted)
                LinearProgressIndicator(Modifier.fillMaxWidth().padding(top = 4.dp))
            }
        }
    }
}

@Composable
private fun MenuItem(title: String, on: Boolean, onClick: () -> Unit) {
    Text(
        title, fontSize = 15.sp, fontWeight = if (on) FontWeight.SemiBold else FontWeight.Normal, color = if (on) Color.White else DgInk,
        modifier = Modifier.background(if (on) DgTeal else Color.Transparent, RoundedCornerShape(10.dp)).clickable(onClick = onClick)
            .padding(horizontal = 14.dp, vertical = 10.dp),
    )
}

@Composable
private fun Content(c: BoxController, page: Page, modifier: Modifier) {
    val s = c.state
    val h = s.health
    val idle = !s.busy
    Column(modifier.verticalScroll(rememberScrollState()).padding(20.dp), verticalArrangement = Arrangement.spacedBy(14.dp)) {
        Text(page.title, fontSize = 26.sp, fontWeight = FontWeight.SemiBold)
        when (page) {
            Page.INFO -> {
                val i = s.info
                Card {
                    Fact("Model", i.model); if (i.soc.isNotEmpty()) Fact("SoC", i.soc); Fact("Android", i.android); Fact("Kernel", i.kernel.trim())
                    Fact("CPU cores", i.cores.toString()); Fact("Memory", i.memory); Fact("Storage", i.storage); Fact("Display", i.display)
                    if (i.gpu.isNotEmpty()) Fact("GPU", i.gpu)
                }
                Card {
                    Fact("Box", i.version)
                    Fact("System", if (h.system) h.name + if (i.systemSize.isNotEmpty()) " · ${i.systemSize}" else "" else "not installed")
                    Fact("Desktop", if (h.desktop) "installed" else "not installed")
                    Fact("Turnip (Vulkan)", if (h.turnip.installed) h.turnip.version.ifEmpty { "custom build" } else "not installed")
                    Fact("Zink (OpenGL)", if (h.zink.installed) h.zink.version.ifEmpty { "custom build" } else "not installed")
                }
                OutlinedButton(onClick = { c.copyReport() }) { Text("Copy report") }
            }
            Page.CPU -> {
                Test("Probe device", "Reads the device features the Linux system depends on.", idle) { c.diagnostics(0) }
                Test("Seccomp trap speed", "How fast a filtered system call is handled.", idle) { c.diagnostics(1) }
                Test("Seccomp path translation (proot replacement test)", "Translates file paths inside the process with a seccomp trap, with no tracer, and times it against proot. Also checks threads, fork and exec.", idle) { c.diagnostics(8) }
                Test("Run the system without proot (boxld)", "Starts real programs from the installed system through the new loader: root id, symlinks, scripts, nested exec, apk, and fork+exec and stat speed.", idle) { c.diagnostics(9) }
                Test("proot system call benchmark", "Times system calls through the container layer.", idle && h.system) { c.diagnostics(2) }
                Test("Native against proot benchmark", "The same work run natively and inside the container.", idle && h.system) { c.diagnostics(3) }
                Result(s)
            }
            Page.GFX -> {
                Toggle("Frame-rate counter", "Shows the desktop's frames per second in the top-left corner of the screen. Takes effect the next time the desktop runs.", s.fpsOverlay) { c.toggleFpsOverlay() }
                Test("GPU test: Vulkan and OpenGL", "A Vulkan compute job and an off-screen OpenGL ES draw through Zink. Prints PASS or FAIL for each.", idle && h.system) { c.testGpu() }
                Test("Vulkan device summary", "Runs vulkaninfo inside the system and lists the GPU and driver.", idle && h.system) { c.runCheck("vulkaninfo --summary") }
                Test("Android EGL extensions", "Which buffer-sharing extensions Android's EGL offers.", idle) { c.diagnostics(4) }
                Test("Android Vulkan extensions", "Which buffer-sharing extensions Android's Vulkan offers.", idle) { c.diagnostics(5) }
                Test("Zero-copy buffer test", "Passes a graphics buffer between processes without copying it.", idle) { c.diagnostics(6) }
                Test("Linux buffer on Android test", "A buffer allocated and drawn by the Linux GPU driver (as a desktop compositor would) is passed to Android, which imports and reads it.", idle && h.system) { c.diagnostics(7) }
                Test("Vulkan cube", "Opens a spinning cube drawn through Turnip. Back returns here.", idle && h.system) { c.show("MESA_VK_WSI_DEBUG=sw vkcube --wsi wayland") }
                Test("OpenGL triangle", "Opens a triangle drawn through Zink. Back returns here.", idle && h.system) { c.showOpenGlTriangle() }
                Result(s)
            }
            Page.DRIVERS -> for (d in Driver.values()) DriverCard(c, d)
            Page.INPUT -> {
                Test("Input test", "Shows keyboard, mouse and touch events as the system receives them.", idle && h.system) { c.show("stdbuf -oL weston-eventdemo") }
            }
            Page.LOG -> {
                Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                    OutlinedButton(onClick = { c.copyLog() }, enabled = s.log.isNotEmpty()) { Text("Copy") }
                    OutlinedButton(onClick = { c.clearLog() }, enabled = s.log.isNotEmpty() && idle) { Text("Clear") }
                }
                LogBox(s.log.ifEmpty { "No tests have run yet." }, Modifier.height(420.dp))
            }
        }
    }
}

@Composable
private fun Card(content: @Composable () -> Unit) {
    Surface(shape = RoundedCornerShape(14.dp), color = DgCard, border = BorderStroke(1.dp, DgRule), modifier = Modifier.fillMaxWidth()) {
        Column(Modifier.padding(horizontal = 16.dp, vertical = 8.dp)) { content() }
    }
}

@Composable
private fun Fact(label: String, value: String) {
    Row(Modifier.fillMaxWidth().padding(vertical = 5.dp), horizontalArrangement = Arrangement.spacedBy(16.dp)) {
        Text(label, color = DgMuted, fontSize = 14.sp, modifier = Modifier.width(150.dp))
        Text(value, fontSize = 14.sp, modifier = Modifier.weight(1f))
    }
}

@Composable
private fun Test(title: String, about: String, enabled: Boolean, run: () -> Unit) {
    Surface(shape = RoundedCornerShape(14.dp), color = DgCard, border = BorderStroke(1.dp, DgRule), modifier = Modifier.fillMaxWidth()) {
        Row(Modifier.padding(16.dp), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(12.dp)) {
            Column(Modifier.weight(1f)) {
                Text(title, fontWeight = FontWeight.SemiBold, fontSize = 16.sp)
                Text(about, color = DgMuted, fontSize = 13.sp)
            }
            Button(onClick = run, enabled = enabled, shape = RoundedCornerShape(50)) { Text("Run") }
        }
    }
}

/** A setting that stays on between visits: the button shows its current state and the next tap flips it. */
@Composable
private fun Toggle(title: String, about: String, on: Boolean, toggle: () -> Unit) {
    Surface(shape = RoundedCornerShape(14.dp), color = DgCard, border = BorderStroke(1.dp, DgRule), modifier = Modifier.fillMaxWidth()) {
        Row(Modifier.padding(16.dp), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(12.dp)) {
            Column(Modifier.weight(1f)) {
                Text(title, fontWeight = FontWeight.SemiBold, fontSize = 16.sp)
                Text(about, color = DgMuted, fontSize = 13.sp)
            }
            Button(onClick = toggle, shape = RoundedCornerShape(50)) { Text(if (on) "On" else "Off") }
        }
    }
}

/** The last lines of the log, so a test's result shows right under the button that started it. */
@Composable
private fun Result(s: BoxState) {
    if (s.log.isEmpty()) return
    Text("Latest output", color = DgMuted, fontSize = 13.sp)
    LogBox(s.log.trimEnd().lines().takeLast(14).joinToString("\n"), Modifier.heightIn(max = 300.dp))   // inside a scrolling page, so it needs a height limit
}

@Composable
private fun LogBox(text: String, modifier: Modifier) {
    val scroll = rememberScrollState()
    LaunchedEffect(text) { scroll.scrollTo(Int.MAX_VALUE) }
    Text(
        text, fontFamily = FontFamily.Monospace, fontSize = 12.sp, lineHeight = 17.sp, color = DgMint,
        modifier = modifier.fillMaxWidth().background(DgConsole, RoundedCornerShape(12.dp)).verticalScroll(scroll).padding(14.dp),
    )
}

@Composable
private fun DriverCard(c: BoxController, d: Driver) {
    val s = c.state
    val h = s.health
    val p = h.part(d)
    val b = h.bundled(d)
    val idle = !s.busy && h.system
    var link by remember { mutableStateOf(false) }
    Surface(shape = RoundedCornerShape(14.dp), color = DgCard, border = BorderStroke(1.dp, DgRule), modifier = Modifier.fillMaxWidth()) {
        Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text("${d.title} (${if (d == Driver.TURNIP) "Vulkan" else "OpenGL"})", fontWeight = FontWeight.SemiBold, fontSize = 17.sp, modifier = Modifier.weight(1f))
                Text(if (p.installed) "Installed" else "Not installed", color = if (p.installed) DgGood else DgBad, fontWeight = FontWeight.SemiBold, fontSize = 13.sp)
            }
            Text(d.subtitle, color = DgMuted, fontSize = 13.sp)
            Text(
                if (p.installed) "Installed: ${p.version.ifEmpty { "custom build" }} (${when (p.source) { "bundled" -> "bundled"; "file" -> "from file"; "link" -> "from link"; else -> "source unknown" }})"
                else "Nothing installed.", fontSize = 14.sp,
            )
            Text(if (b != null) "Bundled copy: ${b.ifEmpty { "build" }}" + if (p.installed && p.source == "bundled" && p.version == b) ". Same as installed." else "" else "No bundled copy in this build.", fontSize = 14.sp, color = DgMuted)
            Spacer(Modifier.height(4.dp))
            Row(Modifier.horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                OutlinedButton(onClick = { c.installBundled(d) }, enabled = idle && b != null) { Text(if (p.installed) "Reinstall bundled" else "Install bundled") }
                OutlinedButton(onClick = { c.pickDriver(d) }, enabled = idle) { Text("Update from file") }
                OutlinedButton(onClick = { link = true }, enabled = idle) { Text("Update from link") }
                OutlinedButton(onClick = { c.openDriverPage() }) { Text("Download page") }
            }
            Text("An update replaces only ${d.title}. The other driver and the system stay as they are.", color = DgMuted, fontSize = 12.sp)
        }
    }
    if (link) AlertDialog(
        onDismissRequest = { link = false },
        title = { Text("${d.title} update") },
        text = { OutlinedTextField(value = s.driverUrl, onValueChange = { s.driverUrl = it }, label = { Text("Link to a driver archive (.tar.gz)") }, singleLine = true) },
        confirmButton = { TextButton(onClick = { link = false; c.installDriverFromUrl(d) }, enabled = s.driverUrl.isNotBlank()) { Text("Install") } },
        dismissButton = { TextButton(onClick = { link = false }) { Text("Cancel") } },
    )
}
