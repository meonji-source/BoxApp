package dev.box

import androidx.activity.compose.BackHandler
import androidx.compose.animation.core.Animatable
import androidx.compose.animation.core.Easing
import androidx.compose.animation.core.LinearEasing
import androidx.compose.animation.core.RepeatMode
import androidx.compose.animation.core.animateIntAsState
import androidx.compose.animation.core.infiniteRepeatable
import androidx.compose.animation.core.rememberInfiniteTransition
import androidx.compose.animation.core.animateFloat
import androidx.compose.animation.core.snap
import androidx.compose.animation.core.tween
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.focusable
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.material3.LocalContentColor
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.Typography
import androidx.compose.material3.darkColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateMapOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.drawWithContent
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.graphics.drawscope.clipRect
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.input.key.Key
import androidx.compose.ui.input.key.KeyEventType
import androidx.compose.ui.input.key.key
import androidx.compose.ui.input.key.onPreviewKeyEvent
import androidx.compose.ui.input.key.type
import androidx.compose.ui.layout.onGloballyPositioned
import androidx.compose.ui.layout.positionInParent
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.text.input.VisualTransformation
import androidx.compose.ui.text.font.Font
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.TextUnit
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import kotlinx.coroutines.delay
import kotlin.math.floor
import kotlin.math.roundToInt

// ---------------------------------------------------------------- the look: a Setup utility in the logo's colours

private val Night = Color(0xFF0E1A1A)
private val Mint = Color(0xFFA8F0DC)
private val Deep = Color(0xFF0B4F4A)
private val Rule = Color(0xFF19A58B)
private val Dim = Color(0xFF7FB5A5)
private val Amber = Color(0xFFF2C14E)
private val Coral = Color(0xFFFF8A7A)
private val Vt = FontFamily(Font(R.font.vt323))

private val StepEasing = Easing { x -> floor(x * 5f) / 5f }
private val FourSteps = Easing { x -> floor(x * 4f) / 4f }
private val EightSteps = Easing { x -> floor(x * 8f) / 8f }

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

@Composable
fun BoxTheme(content: @Composable () -> Unit) {
    MaterialTheme(
        colorScheme = darkColorScheme(primary = Mint, onPrimary = Night, background = Night, onBackground = Mint, surface = Night, onSurface = Mint),
        typography = Typography().withFont(Vt),
    ) { CompositionLocalProvider(LocalContentColor provides Mint) { content() } }
}

@Composable
private fun BText(t: String, modifier: Modifier = Modifier, color: Color = Mint, size: TextUnit = 22.sp, spacing: TextUnit = TextUnit.Unspecified) =
    Text(t, modifier, color = color, fontSize = size, lineHeight = size * 1.18f, fontFamily = Vt, letterSpacing = spacing)

@Composable
private fun Modifier.tap(enabled: Boolean = true, onClick: () -> Unit): Modifier =
    clickable(enabled = enabled, interactionSource = remember { MutableInteractionSource() }, indication = null, onClick = onClick)

private fun Modifier.doubleBorder() = border(1.5.dp, Rule).padding(2.dp).border(1.5.dp, Rule)

@Composable
private fun DoubleRule() {
    Canvas(Modifier.fillMaxWidth().height(5.dp)) {
        val t = 1.5.dp.toPx()
        drawRect(Rule, size = Size(size.width, t))
        drawRect(Rule, topLeft = Offset(0f, 3.5.dp.toPx()), size = Size(size.width, t))
    }
}

/** Rows redraw top to bottom after a tab change, stepping in from the side you are moving towards. */
@Composable
private fun Modifier.reveal(index: Int, key: Any, dir: Int, reduce: Boolean): Modifier {
    val a = remember(key) { Animatable(if (reduce) 1f else 0f) }
    LaunchedEffect(key) {
        if (!reduce) { delay(minOf(index, 14) * 28L); a.animateTo(1f, tween(240, easing = FourSteps)) }
    }
    val px = with(LocalDensity.current) { 16.dp.toPx() }
    return graphicsLayer { alpha = a.value; translationX = (1f - a.value) * px * dir }
}

/** The help text is drawn in line by line, like a screen redraw. */
@Composable
private fun Modifier.scan(key: Any, reduce: Boolean): Modifier {
    val a = remember(key) { Animatable(if (reduce) 1f else 0f) }
    LaunchedEffect(key) { if (!reduce) a.animateTo(1f, tween(320, easing = EightSteps)) }
    return drawWithContent { clipRect(bottom = size.height * a.value) { this@drawWithContent.drawContent() } }
}

/** The logo: three faces of an isometric cube with a prompt on the left one (docs/logo.svg). */
@Composable
private fun LogoMark(height: Dp) {
    Canvas(Modifier.size(width = height * 0.8625f, height = height)) {
        val k = size.height / 160f
        fun face(color: Color, vararg p: Float) {
            val path = Path()
            for (i in 0 until p.size / 2) { val x = (p[i * 2] - 31f) * k; val y = (p[i * 2 + 1] - 20f) * k; if (i == 0) path.moveTo(x, y) else path.lineTo(x, y) }
            path.close()
            drawPath(path, color)
        }
        face(Mint, 100f, 20f, 169f, 60f, 100f, 100f, 31f, 60f)
        face(Deep, 31f, 60f, 100f, 100f, 100f, 180f, 31f, 140f)
        face(Rule, 100f, 100f, 169f, 60f, 169f, 140f, 100f, 180f)
    }
}

// ---------------------------------------------------------------- what a screen is made of

private enum class Kind { Plain, Ok, Warn, Bad, Dim }

private fun Kind.color() = when (this) { Kind.Plain -> Mint; Kind.Ok -> Mint; Kind.Warn -> Amber; Kind.Bad -> Coral; Kind.Dim -> Dim }

private sealed class BiosItem
private class Head(val title: String) : BiosItem()
private class Line(val text: String, val kind: Kind = Kind.Dim) : BiosItem()
private class Bar(val value: Float, val label: String) : BiosItem()
private class Entry(
    val label: String, val value: String = "", val kind: Kind = Kind.Plain, val help: String = "",
    val enabled: Boolean = true, val action: (() -> Unit)? = null,
) : BiosItem()

private class Option(val label: String, val action: () -> Unit)

private sealed class Popup
private class Menu(val title: String, val message: String, val options: List<Option>) : Popup()
private class Prompt(
    val title: String, val message: String, val initial: String,
    val allowEmpty: Boolean = false, val secret: Boolean = false, val onOk: (String) -> Unit,
) : Popup()

private class Nav(val popup: (Popup) -> Unit, val tab: (String) -> Unit)

private const val T_INSTALL = "Install"
private const val T_INFO = "System Info"
private const val T_COMPONENTS = "Components"
private const val T_TOOLS = "Tools"
private const val T_TERMINAL = "Terminal"
private const val T_SERVICES = "Services"
private const val T_EXIT = "Exit"

// ---------------------------------------------------------------- the app

@Composable
fun BoxApp(c: BoxController) {
    BoxTheme {
        Box(Modifier.fillMaxSize().background(Night)) {
            when (c.state.screen) {
                Screen.LAUNCH -> LaunchScreen(c)
                Screen.SETUP -> SetupShell(c)
                Screen.INSTALLER -> InstallerScreen(c)
            }
        }
    }
}

/** What you see on every normal launch: the cube animation with a start-up report, then the desktop starts. */
@Composable
private fun LaunchScreen(c: BoxController) {
    val s = c.state
    val i = s.info
    val h = s.health
    val blink = rememberInfiniteTransition(label = "hint").animateFloat(1f, 0.2f, infiniteRepeatable(tween(600, easing = LinearEasing), RepeatMode.Reverse), label = "a")
    Box(Modifier.fillMaxSize()) {
        if (c.reduceMotion) LaunchedEffect(Unit) { delay(1500); c.launchDone() }
        else BootAnimation(onDone = { c.launchDone() }, modifier = Modifier.fillMaxSize())
        Column(Modifier.align(Alignment.TopStart).padding(28.dp)) {
            BText("Box ${i.version}", size = 28.sp, spacing = 2.sp)
            BText("Linux on ${i.model}", color = Dim, size = 20.sp)
            Spacer(Modifier.height(14.dp))
            val rows = listOf(
                "Memory" to i.memory.substringBefore(" ·"),
                "GPU" to i.gpu.ifEmpty { i.soc },
                "Vulkan" to if (h.turnip.installed) "Turnip · ${h.turnip.version.ifEmpty { "custom build" }}" else "not installed",
                "OpenGL" to if (h.zink.installed) "Zink · ${h.zink.version.ifEmpty { "custom build" }}" else "not installed",
                "System" to if (h.system) h.name else "not installed",
                "Desktop" to if (h.desktop) "labwc, foot" else "not installed",
            )
            for ((k, v) in rows) if (v.isNotEmpty()) Row {
                BText(k, Modifier.width(96.dp), color = Dim, size = 20.sp)
                BText(v, size = 20.sp)
            }
        }
        Column(Modifier.align(Alignment.BottomStart).padding(28.dp)) {
            BText("Press F2 or hold both volume keys for Setup", color = Amber, size = 24.sp, modifier = Modifier.graphicsLayer { alpha = blink.value })
            BText("Booting desktop. Leaving Setup boots it right away. Tap to skip this animation.", color = Dim, size = 18.sp)
        }
    }
}

@Composable
private fun SetupShell(c: BoxController) {
    val s = c.state
    val h = s.health
    val reduce = c.reduceMotion
    val tabs = if (h.system) listOf(T_INFO, T_COMPONENTS, T_TOOLS, T_TERMINAL, T_SERVICES, T_EXIT) else listOf(T_INSTALL, T_INFO, T_EXIT)
    var tabName by rememberSaveable { mutableStateOf("") }
    val tab = if (tabName in tabs) tabName else tabs[0]
    val tabIndex = tabs.indexOf(tab)
    var dir by remember { mutableIntStateOf(1) }
    val sel = remember { mutableStateMapOf<String, Int>() }
    var popup by remember { mutableStateOf<Popup?>(null) }
    var popupSel by remember { mutableIntStateOf(0) }
    val root = remember { FocusRequester() }

    fun goTab(name: String) {
        if (name == tab || name !in tabs) return
        dir = if (tabs.indexOf(name) > tabIndex) 1 else -1
        tabName = name
    }
    fun shift(d: Int) { val n = tabIndex + d; if (n in tabs.indices) goTab(tabs[n]) }
    val ui = Nav(popup = { popup = it; popupSel = 0 }, tab = { goTab(it) })
    val items = buildItems(tab, c, ui)

    fun selectable(i: Int) = i in items.indices && (items[i] as? Entry)?.enabled == true
    val cur = sel[tab]?.takeIf { selectable(it) } ?: items.indices.firstOrNull { selectable(it) } ?: -1
    fun move(d: Int) {
        var i = cur + d
        while (i in items.indices && !selectable(i)) i += d
        if (i in items.indices) sel[tab] = i
    }
    fun activate() { (items.getOrNull(cur) as? Entry)?.takeIf { it.enabled }?.action?.invoke() }

    fun exitMenu(): Popup = if (h.ready) Menu("Exit Setup", "Leave Setup and start the desktop?", listOf(
        Option("Exit and start desktop") { c.startDesktop() }, Option("Close Box") { c.closeBox() }, Option("Cancel") {}))
    else Menu("Exit Setup", "There is no desktop to start yet.", listOf(Option("Close Box") { c.closeBox() }, Option("Cancel") {}))
    fun askExit() { ui.popup(exitMenu()) }

    BackHandler { if (popup != null) popup = null else askExit() }
    LaunchedEffect(tab, popup) { if (tab != T_TERMINAL && popup !is Prompt) root.requestFocus() }
    LaunchedEffect(tab) { if (tab == T_SERVICES) while (true) { c.servicesRefresh(); delay(2000) }; if (tab == T_INFO) c.refreshInfo() }

    Column(
        Modifier.fillMaxSize().focusRequester(root).focusable().onPreviewKeyEvent { e ->
            if (e.type != KeyEventType.KeyDown) return@onPreviewKeyEvent false
            val p = popup
            if (p is Menu) {
                when (e.key) {
                    Key.DirectionUp -> popupSel = (popupSel - 1).coerceAtLeast(0)
                    Key.DirectionDown -> popupSel = (popupSel + 1).coerceAtMost(p.options.size - 1)
                    Key.Enter, Key.NumPadEnter -> { popup = null; p.options[popupSel].action() }
                    Key.Escape -> popup = null
                }
                return@onPreviewKeyEvent true
            }
            if (p is Prompt || tab == T_TERMINAL) return@onPreviewKeyEvent false
            when (e.key) {
                Key.DirectionLeft -> shift(-1)
                Key.DirectionRight -> shift(1)
                Key.DirectionUp -> move(-1)
                Key.DirectionDown -> move(1)
                Key.Enter, Key.NumPadEnter -> activate()
                Key.Escape, Key.F10 -> askExit()
                Key.F9 -> if (!s.busy) c.installEverything()
                else -> return@onPreviewKeyEvent false
            }
            true
        },
    ) {
        Row(
            Modifier.fillMaxWidth().background(Deep).padding(vertical = 4.dp),
            horizontalArrangement = Arrangement.Center, verticalAlignment = Alignment.CenterVertically,
        ) {
            LogoMark(22.dp)
            BText("Box Setup Utility", Modifier.padding(start = 10.dp), spacing = 2.sp)
        }
        TabBar(tabs, tabIndex, reduce) { goTab(tabs[it]) }
        DoubleRule()
        BoxWithConstraints(Modifier.weight(1f).fillMaxWidth()) {
            val wide = maxWidth >= 720.dp
            if (tab == T_TERMINAL) {
                Box(Modifier.fillMaxSize().padding(8.dp).doubleBorder().reveal(0, tab, dir, reduce)) {
                    TerminalPane(c.terminal, onTab = { shift(it) }, modifier = Modifier.fillMaxSize())
                }
            } else {
                val help = (items.getOrNull(cur) as? Entry)?.help.orEmpty()
                if (wide) Row(Modifier.fillMaxSize()) {
                    ItemList(items, cur, tab, dir, reduce, { i -> sel[tab] = i; (items.getOrNull(i) as? Entry)?.takeIf { it.enabled }?.action?.invoke() }, Modifier.weight(1f).fillMaxHeight())
                    HelpPanel(help, reduce, Modifier.width(320.dp).fillMaxHeight())
                } else Column(Modifier.fillMaxSize()) {
                    ItemList(items, cur, tab, dir, reduce, { i -> sel[tab] = i; (items.getOrNull(i) as? Entry)?.takeIf { it.enabled }?.action?.invoke() }, Modifier.weight(1f).fillMaxWidth())
                    HelpPanel(help, reduce, Modifier.fillMaxWidth().heightIn(max = 150.dp))
                }
            }
        }
        DoubleRule()
        KeyLegend(tab, h, s.busy, { shift(-1) }, { shift(1) }, { activate() }, { c.installEverything() }, { askExit() })
    }
    popup?.let { p ->
        PopupLayer(p, popupSel, { popupSel = it }, { popup = null })
    }
}

@Composable
private fun TabBar(tabs: List<String>, selected: Int, reduce: Boolean, onSelect: (Int) -> Unit) {
    val pos = remember { mutableStateMapOf<Int, IntArray>() }
    val target = pos[selected]
    val spec = if (reduce) snap<Int>() else tween<Int>(180, easing = StepEasing)
    val x by animateIntAsState(target?.get(0) ?: 0, spec, label = "tabx")
    val w by animateIntAsState(target?.get(1) ?: 0, spec, label = "tabw")
    Box(Modifier.fillMaxWidth().padding(start = 12.dp, end = 12.dp, top = 8.dp).horizontalScroll(rememberScrollState())) {
        Box(Modifier.offset { IntOffset(x, 0) }.width(with(LocalDensity.current) { w.toDp() }).height(30.dp).background(Mint))
        Row(horizontalArrangement = Arrangement.spacedBy(4.dp)) {
            tabs.forEachIndexed { i, name ->
                BText(
                    name, color = if (i == selected) Night else Mint,
                    modifier = Modifier.onGloballyPositioned { pos[i] = intArrayOf(it.positionInParent().x.roundToInt(), it.size.width) }
                        .tap { onSelect(i) }.padding(horizontal = 16.dp, vertical = 2.dp),
                )
            }
        }
    }
}

@Composable
private fun ItemList(items: List<BiosItem>, cur: Int, tab: String, dir: Int, reduce: Boolean, onTap: (Int) -> Unit, modifier: Modifier) {
    val state = rememberLazyListState()
    LaunchedEffect(cur, tab) {
        if (cur >= 0 && state.layoutInfo.visibleItemsInfo.none { it.index == cur }) state.animateScrollToItem((cur - 2).coerceAtLeast(0))
    }
    LazyColumn(modifier.padding(top = 4.dp), state = state) {
        itemsIndexed(items) { i, item ->
            val m = Modifier.reveal(i, tab to dir, dir, reduce)
            when (item) {
                is Head -> BText(item.title, m.padding(start = 14.dp, end = 14.dp, top = 10.dp, bottom = 2.dp), color = Rule, spacing = 1.sp)
                is Line -> BText(item.text, m.padding(horizontal = 14.dp), color = item.kind.color(), size = 20.sp)
                is Bar -> Row(m.padding(horizontal = 14.dp, vertical = 3.dp), verticalAlignment = Alignment.CenterVertically) {
                    Box(Modifier.weight(1f).height(18.dp).border(1.5.dp, Rule).padding(2.dp)) {
                        Box(Modifier.fillMaxWidth(item.value.coerceIn(0f, 1f)).fillMaxHeight().background(Mint))
                    }
                    BText(item.label, Modifier.padding(start = 10.dp))
                }
                is Entry -> {
                    val on = i == cur
                    Row(
                        m.fillMaxWidth().background(if (on) Mint else Color.Transparent).tap(item.enabled || item.action == null) { onTap(i) }
                            .padding(horizontal = 14.dp, vertical = 1.dp),
                        horizontalArrangement = Arrangement.spacedBy(16.dp),
                    ) {
                        BText(item.label, Modifier.weight(1f), color = if (on) Night else if (item.enabled) Mint else Dim)
                        BText(item.value, color = if (on) Night else item.kind.color())
                    }
                }
            }
        }
    }
}

@Composable
private fun HelpPanel(text: String, reduce: Boolean, modifier: Modifier) {
    Box(modifier.padding(8.dp)) {
        Column(Modifier.fillMaxWidth().doubleBorder().padding(12.dp)) {
            BText("Item Help", Modifier.align(Alignment.CenterHorizontally), color = Rule)
            Spacer(Modifier.height(8.dp))
            BText(text, Modifier.scan(text, reduce), size = 20.sp)
        }
    }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun KeyLegend(tab: String, h: Health, busy: Boolean, onLeft: () -> Unit, onRight: () -> Unit, onEnter: () -> Unit, onInstall: () -> Unit, onExit: () -> Unit) {
    @Composable fun K(k: String, label: String, enabled: Boolean = true, action: () -> Unit = {}) {
        Row(Modifier.tap(enabled, action).graphicsLayer { alpha = if (enabled) 1f else 0.45f }) {
            BText(k, Modifier.background(Mint).padding(horizontal = 6.dp), color = Night, size = 16.sp)
            BText(label, Modifier.padding(start = 6.dp), size = 16.sp)
        }
    }
    FlowRow(Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 8.dp), horizontalArrangement = Arrangement.spacedBy(24.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
        if (tab == T_TERMINAL) {
            K("Alt+←→", "Tab"); K("Ctrl+C", "Stop"); K("Shift+PgUp", "Scroll back")
        } else {
            K("←→", "Tab") { onRight() }; K("↑↓", "Select"); K("Enter", "Open", true, onEnter)
            if (tab == T_COMPONENTS || tab == T_EXIT || tab == T_INSTALL) K("F9", "Install everything", !busy, onInstall)
        }
        K("F10", "Exit and start desktop", h.ready, onExit)
        if (tab != T_TERMINAL) K("Esc", "Back", true, onExit)
    }
}

@Composable
private fun PopupLayer(p: Popup, sel: Int, onSel: (Int) -> Unit, onClose: () -> Unit) {
    Box(Modifier.fillMaxSize().background(Color(0xAA000000)).tap(true, onClose), contentAlignment = Alignment.Center) {
        Column(Modifier.width(440.dp).background(Deep).doubleBorder().tap(true) {}) {
            when (p) {
                is Menu -> {
                    BText(p.title, Modifier.fillMaxWidth().background(Mint).padding(vertical = 2.dp), color = Night, spacing = 1.sp)
                    if (p.message.isNotEmpty()) BText(p.message, Modifier.padding(horizontal = 16.dp, vertical = 10.dp), size = 20.sp)
                    p.options.forEachIndexed { i, o ->
                        BText(o.label, Modifier.fillMaxWidth().background(if (i == sel) Mint else Color.Transparent)
                            .tap(true) { onClose(); o.action() }.padding(horizontal = 16.dp, vertical = 1.dp), color = if (i == sel) Night else Mint)
                    }
                    Spacer(Modifier.height(8.dp))
                }
                is Prompt -> {
                    var text by remember { mutableStateOf(p.initial) }
                    val fr = remember { FocusRequester() }
                    LaunchedEffect(Unit) { fr.requestFocus() }
                    BText(p.title, Modifier.fillMaxWidth().background(Mint).padding(vertical = 2.dp), color = Night, spacing = 1.sp)
                    BText(p.message, Modifier.padding(horizontal = 16.dp, vertical = 10.dp), size = 20.sp)
                    BasicTextField(
                        value = text, onValueChange = { text = it }, singleLine = true,
                        textStyle = TextStyle(color = Mint, fontFamily = Vt, fontSize = 22.sp),
                        cursorBrush = SolidColor(Mint),
                        visualTransformation = if (p.secret) PasswordVisualTransformation() else VisualTransformation.None,
                        modifier = Modifier.padding(horizontal = 16.dp).fillMaxWidth().border(1.5.dp, Rule).padding(8.dp).focusRequester(fr).onPreviewKeyEvent { e ->
                            if (e.type != KeyEventType.KeyDown) return@onPreviewKeyEvent false
                            when (e.key) {
                                Key.Enter, Key.NumPadEnter -> { onClose(); if (text.isNotBlank() || p.allowEmpty) p.onOk(if (p.secret) text else text.trim()); true }
                                Key.Escape -> { onClose(); true }
                                else -> false
                            }
                        },
                    )
                    Row(Modifier.padding(16.dp), horizontalArrangement = Arrangement.spacedBy(28.dp)) {
                        BText("[ Ok ]", Modifier.background(Mint).tap(true) { onClose(); if (text.isNotBlank() || p.allowEmpty) p.onOk(if (p.secret) text else text.trim()) }.padding(horizontal = 10.dp), color = Night)
                        BText("[ Cancel ]", Modifier.tap(true, onClose).padding(horizontal = 10.dp))
                    }
                }
            }
        }
    }
}

// ---------------------------------------------------------------- the content of each tab

private fun progressItems(s: BoxState): List<BiosItem> {
    if (!s.busy && s.step.isEmpty()) return emptyList()
    val out = ArrayList<BiosItem>()
    out.add(Head("Progress"))
    out.add(Line(s.step.ifEmpty { s.status }, Kind.Plain))
    if (s.progress >= 0f) out.add(Bar(s.progress, "${(s.progress * 100).toInt()}%"))
    s.log.trimEnd().lines().takeLast(3).filter { it.isNotBlank() }.forEach { out.add(Line(it.take(90), Kind.Dim)) }
    return out
}

private fun partLabel(installed: Boolean, ready: Boolean, ok: String, readyText: String, missing: String): Pair<String, Kind> =
    if (installed) "[Installed]  $ok" to Kind.Ok else if (ready) "[Ready]  $readyText" to Kind.Warn else "[Not installed]  $missing" to Kind.Bad

private fun sourceText(s: String) = when (s) { "bundled" -> "bundled"; "file" -> "from file"; "link" -> "from link"; else -> "source unknown" }

private fun driverEntry(d: Driver, c: BoxController, ui: Nav): Entry {
    val h = c.state.health
    val p = h.part(d)
    val b = h.bundled(d)
    val (value, kind) = partLabel(
        p.installed, b != null && h.system,
        "${p.version.ifEmpty { "custom build" }} · ${sourceText(p.source)}",
        "${b.orEmpty().ifEmpty { "build" }} · bundled, no download", "not in this build",
    )
    val help = "${d.title}: ${d.subtitle}.\n\n" +
        (if (p.installed) "Installed: ${p.version.ifEmpty { "custom build" }} (${sourceText(p.source)})\n" else "Not installed.\n") +
        (if (b != null) "Bundled copy: ${b.ifEmpty { "build" }}" + (if (p.installed && p.source == "bundled" && p.version == b) ". Same as installed." else "") + "\n" else "No bundled copy in this build.\n") +
        "\nAn update replaces only ${d.title}. The other driver and the system stay as they are."
    return Entry("${d.title} (${if (d == Driver.TURNIP) "Vulkan" else "OpenGL"})", value, kind, help, !c.state.busy) {
        val opts = ArrayList<Option>()
        if (b != null && h.system) opts.add(Option(if (p.installed) "Reinstall bundled copy" else "Install bundled copy") { c.installBundled(d) })
        opts.add(Option("Update from file...") { c.pickDriver(d) })
        opts.add(Option("Update from link...") { ui.popup(Prompt("${d.title} update", "Link to a driver archive (.tar.gz):", c.state.driverUrl) { u -> c.state.driverUrl = u; c.installDriverFromUrl(d) }) })
        opts.add(Option("Open download page") { c.openDriverPage() })
        opts.add(Option("Cancel") {})
        ui.popup(Menu(d.title, "", opts))
    }
}

/** The account the new system is set up with. Shown on Install (before) and Components (to re-apply later). */
private fun accountItems(c: BoxController, ui: Nav, applyNow: Boolean): List<BiosItem> {
    val s = c.state
    val p = s.profile
    fun field(label: String, value: String, help: String, title: String, msg: String, initial: String, allowEmpty: Boolean = false, set: (String) -> Unit) =
        Entry(label, value, Kind.Plain, help, !s.busy) { ui.popup(Prompt(title, msg, initial, allowEmpty) { set(it) }) }
    val out = ArrayList<BiosItem>()
    out.add(field("Hostname", p.hostname, "The name of this computer on the network. Letters, digits and hyphens.", "Hostname", "Letters, digits and hyphens:", p.hostname) { c.setProfile(p.copy(hostname = it)) })
    out.add(field("Username", p.username.ifEmpty { "(root only)" }, "A login for everyday use, with sudo-style access through the wheel group. Leave it empty to use root only.", "Username", "Lowercase letters, digits, _ and -. Empty means root only:", p.username, true) { c.setProfile(p.copy(username = it)) })
    out.add(Entry("Password", if (s.passwordSet) "set" else "none", if (s.passwordSet) Kind.Ok else Kind.Dim,
        "The password for ${ProfileRules.passwordTarget(p)}. It is used once when the account is created and is not stored. Without one the account has no password.", !s.busy) {
        ui.popup(Prompt("Password", "Password for ${ProfileRules.passwordTarget(p)} (empty clears it):", "", true, true) { c.setPassword(it) })
    })
    out.add(field("Timezone", p.timezone, "A zoneinfo name such as Europe/Berlin or Asia/Manila. UTC needs nothing extra; any other one installs the tzdata package.", "Timezone", "Region/City, for example Europe/Berlin:", p.timezone) { c.setProfile(p.copy(timezone = it)) })
    out.add(field("Keyboard layout", p.keyboard, "The layout the desktop uses for a connected keyboard: us, gb, de, fr, es, jp and so on. It is used only if the installed system has that layout.", "Keyboard layout", "Layout name, for example us or de:", p.keyboard) { c.setProfile(p.copy(keyboard = it)) })
    if (applyNow) out.add(Entry("Apply to installed system", "[Enter]", Kind.Plain, "Sets the hostname and timezone, creates the user if missing and sets the password, inside the installed system.", !s.busy && s.health.system) { c.applyAccount() })
    return out
}

private fun buildItems(tab: String, c: BoxController, ui: Nav): List<BiosItem> {
    val s = c.state
    val h = s.health
    val i = s.info
    val out = ArrayList<BiosItem>()
    when (tab) {
        T_INSTALL -> {
            out.add(Line("No system found.", Kind.Warn))
            out.add(Line("Box needs a Linux system before it can start the desktop.", Kind.Dim))
            out.add(Head("Guided installer"))
            out.add(Entry("Start the installer", "[Enter]  recommended", Kind.Ok,
                "Walks you through it: where the system comes from, keyboard, account, timezone, desktop and GPU drivers. Then it installs everything and asks you to restart.", !s.busy) { c.openInstaller() })
            out.add(Head("Install a system"))
            out.add(Entry("Alpine Linux 3.22  (recommended)", "download · needs Wi-Fi", Kind.Plain,
                "Downloads Alpine Linux 3.22 for arm64, unpacks it, sets up the account below, then installs the desktop and both GPU drivers. The drivers are already in the app.\n\nSet the account first if you want one. Keep Box open until it finishes.",
                !s.busy) { c.usePreset(true); c.installEverything() })
            out.add(Entry("Image file...", "pick .tar.gz or .tar.xz", Kind.Plain, "Installs a system from an image file on this device (arm64), then the desktop and drivers.", !s.busy) { c.pickSystemFile() })
            out.add(Entry("Image link...", "paste a URL", Kind.Plain, "Downloads a system image from a link (arm64 .tar.gz or .tar.xz), then installs the desktop and drivers.", !s.busy) {
                ui.popup(Prompt("System image", "Link to an arm64 rootfs archive:", s.url) { u -> s.url = u; c.installEverything() })
            })
            out.add(Head("Account for the new system"))
            out.addAll(accountItems(c, ui, false))
            out.add(Head("Installed automatically afterwards"))
            out.add(Entry("Desktop", "labwc, foot", Kind.Dim, "The desktop session and its terminal.", false))
            for (d in Driver.values()) out.add(Entry("${d.title} (${if (d == Driver.TURNIP) "Vulkan" else "OpenGL"})", "${h.bundled(d)?.ifEmpty { "build" } ?: "not in this build"} · bundled", Kind.Dim, "${d.subtitle}. Already inside the app.", false))
            out.add(Head("Storage"))
            out.add(Entry("Free space", i.freeStorage, Kind.Plain, "Space left on this device for the system image and its files.", false))
            out.addAll(progressItems(s))
        }
        T_INFO -> {
            out.add(Head("Device"))
            out.add(Entry("Model", i.model, help = "Read from the device."))
            if (i.soc.isNotEmpty()) out.add(Entry("SoC", i.soc, help = "The chip in this device."))
            out.add(Entry("Android", i.android, help = "Android version and API level."))
            out.add(Entry("Kernel", i.kernel.trim(), help = "The kernel the Linux system runs on."))
            out.add(Entry("CPU cores", i.cores.toString(), help = "Cores available to the system."))
            out.add(Entry("Memory", i.memory, help = "Total and free RAM right now."))
            out.add(Entry("Storage", i.storage, help = "Space left for the system image and its files."))
            out.add(Entry("Display", i.display, help = "Screen size and density."))
            if (i.gpu.isNotEmpty()) out.add(Entry("GPU", i.gpu, help = "The GPU the drivers talk to."))
            out.add(Head("Box"))
            out.add(Entry("Version", i.version, help = "This build of Box."))
            if (h.system) {
                out.add(Entry("Components", "${h.installedCount} of 4 installed", if (h.installedCount == 4) Kind.Ok else Kind.Warn, "Open Components for the details.") { ui.tab(T_COMPONENTS) })
                out.add(Entry("System", h.name + if (i.systemSize.isNotEmpty()) " · ${i.systemSize}" else "", help = "The installed Linux system and its size on disk."))
                out.add(Entry("Supervisor", if (s.servicesOn) "boxd · Running" else "boxd · Stopped", if (s.servicesOn) Kind.Ok else Kind.Dim, "Runs your enabled services. See the Services tab."))
            }
            out.add(Head("Report"))
            out.add(Entry("Copy report", "[Enter]", Kind.Plain, "Copies this page as text, for bug reports. Versions and sizes only, no personal data.") { c.copyReport() })
        }
        T_COMPONENTS -> {
            out.add(Head("Linux"))
            val (sv, sk) = partLabel(h.system, false, h.name, "", "Alpine 3.22 · needs Wi-Fi")
            out.add(Entry("System", sv, sk, "The Linux system. Replacing it removes the desktop and drivers; Install everything puts them back.", !s.busy) {
                ui.popup(Menu("System", "", listOf(Option(if (h.system) "Replace with Alpine 3.22" else "Install Alpine 3.22") { c.usePreset(true); c.installSystem() }, Option("Cancel") {})))
            })
            val (dv, dk) = partLabel(h.desktop, h.system, "labwc, foot", "ready to install", "installs after the system")
            out.add(Entry("Desktop", dv, dk, "Install or reinstall the desktop and its demo programs.", !s.busy && h.system) { c.installDesktop() })
            out.add(Head("GPU drivers"))
            for (d in Driver.values()) out.add(driverEntry(d, c, ui))
            out.add(Head("Account"))
            out.addAll(accountItems(c, ui, true))
            out.addAll(progressItems(s))
        }
        T_TOOLS -> {
            out.add(Head("Quick commands"))
            out.add(Entry("System info", "[Enter]", Kind.Plain, "Runs uname -a; id; cat /etc/os-release in the Terminal tab and shows the output there.") { c.terminalRun("uname -a; id; cat /etc/os-release"); ui.tab(T_TERMINAL) })
            out.add(Entry("GPU check", "[Enter]", Kind.Plain, "Runs vulkaninfo --summary in the Terminal tab.") { c.terminalRun("vulkaninfo --summary"); ui.tab(T_TERMINAL) })
            out.add(Entry("Test the GPU (Vulkan and OpenGL)", "[Enter]", Kind.Plain, "Vulkan compute and an off-screen OpenGL draw. Prints PASS or FAIL for each in the Terminal tab.", !s.busy) { c.testGpu(); ui.tab(T_TERMINAL) })
            out.add(Entry("Run on screen...", "[Enter]", Kind.Plain, "Runs a command in the full-screen Wayland display instead of the terminal.") {
                ui.popup(Prompt("Run on screen", "Command to run in the Wayland display:", "weston-simple-shm") { cmd -> c.show(cmd) })
            })
            out.add(Head("Demos"))
            out.add(Entry("Desktop terminal (foot)", "[Enter]", help = "A terminal on the Wayland screen.") { c.show("foot") })
            out.add(Entry("Vulkan cube", "[Enter]", help = "Spinning cube drawn through Turnip.") { c.show("MESA_VK_WSI_DEBUG=sw vkcube --wsi wayland") })
            out.add(Entry("OpenGL triangle", "[Enter]", help = "OpenGL through Zink.") { c.showOpenGlTriangle() })
            out.add(Entry("Moving shapes", "[Enter]", help = "Software-drawn test window.") { c.show("weston-simple-shm") })
            out.add(Entry("Flower", "[Enter]", help = "Software-drawn test window.") { c.show("weston-flower") })
            out.add(Entry("Input test", "[Enter]", help = "Shows keyboard and touch events.") { c.show("stdbuf -oL weston-eventdemo") })
            out.add(Head("More"))
            out.add(Entry("Diagnostics", "Show ▸", Kind.Dim, "Probes and benchmarks. Their output prints in the Terminal tab.", !s.busy) {
                fun d(n: Int) = { c.diagnostics(n); ui.tab(T_TERMINAL) }
                ui.popup(Menu("Diagnostics", "", listOf(Option("Probe device", d(0)), Option("Android EGL extensions (dma-buf)", d(4)), Option("Android Vulkan extensions (dma-buf)", d(5)), Option("Zero-copy buffer test", d(6)), Option("Seccomp trap speed", d(1)), Option("Benchmark proot syscalls", d(2)), Option("Benchmark native vs proot", d(3)), Option("Cancel") {})))
            })
            out.add(Entry("Advanced", "Show ▸", Kind.Dim, "Install another system, or your own image. This replaces the current system.", !s.busy) {
                ui.popup(Menu("Install another system", "Replaces the current system.", listOf(
                    Option("Alpine Linux 3.22") { c.usePreset(true); c.installSystem() },
                    Option("Debian (untested)") { c.usePreset(false); c.installSystem() },
                    Option("From a link...") { ui.popup(Prompt("System image", "Link to an arm64 rootfs archive:", s.url) { u -> s.url = u; c.installSystem() }) },
                    Option("From a file...") { c.pickSystemFile() },
                    Option("Cancel") {})))
            })
        }
        T_SERVICES -> {
            out.add(Head("Supervisor"))
            out.add(Entry("Services", if (s.servicesOn) "[Running]" else "[Stopped]", if (s.servicesOn) Kind.Ok else Kind.Dim,
                if (s.servicesOn) "The supervisor is running. Android shows a notification while it is up." else "Start it to run the services you enabled in Linux. Unit files go in /etc/systemd/system."))
            out.add(Entry(if (s.servicesOn) "Stop all services" else "Start services", "[Enter]", Kind.Plain, "Starts or stops the supervisor and every unit.", !s.busy) { c.servicesToggle() })
            out.add(Head("Units"))
            if (s.servicesOn && s.services.isEmpty()) out.add(Line("No unit files found yet. Add one, then run systemctl enable name.", Kind.Dim))
            if (!s.servicesOn) out.add(Line("Start the services to see their units.", Kind.Dim))
            for (u in s.services) {
                val up = u.active == "active"
                val k = if (up) Kind.Ok else if (u.active == "failed") Kind.Bad else Kind.Dim
                out.add(Entry(u.name, "[${u.active.replaceFirstChar { it.uppercase() }}]  ${u.sub}", k, u.description.ifBlank { "Restart or stop this unit." }) {
                    val o = ArrayList<Option>()
                    if (up) { o.add(Option("Restart") { c.serviceAction("restart", u.name) }); o.add(Option("Stop") { c.serviceAction("stop", u.name) }) }
                    else o.add(Option("Start") { c.serviceAction("start", u.name) })
                    o.add(Option("Cancel") {})
                    ui.popup(Menu(u.name, "", o))
                })
            }
        }
        T_EXIT -> {
            out.add(Head("Exit Options"))
            out.add(Entry("Exit and start desktop", "[F10]", Kind.Plain,
                "Leaves Setup and boots the desktop right away. Setup changes (installs, driver updates) apply as you make them, so there is nothing to save.", h.ready && !s.busy) {
                ui.popup(Menu("Exit Setup", "Leave Setup and start the desktop?", listOf(Option("Exit and start desktop") { c.startDesktop() }, Option("Cancel") {})))
            })
            out.add(Entry("Close Box", "desktop not started", Kind.Dim, "Closes the app without starting the desktop.") { c.closeBox() })
            out.add(Head("Defaults"))
            out.add(Entry("Install everything", "[F9]  installs what is missing", Kind.Plain, "Installs whatever is missing: system, desktop, Turnip, Zink. The drivers are bundled in the app.", !s.busy) { c.installEverything() })
            out.addAll(progressItems(s))
        }
    }
    return out
}
