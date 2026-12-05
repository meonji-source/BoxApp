package dev.box

import androidx.activity.compose.BackHandler
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.Font
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

private val Night = Color(0xFF0E1A1A)
private val Mint = Color(0xFFA8F0DC)
private val Deep = Color(0xFF0B4F4A)
private val Rule = Color(0xFF19A58B)
private val Vt = FontFamily(Font(R.font.vt323))

/**
 * Like the command prompt in Windows recovery: it opens from Setup > Recovery, runs one shell inside the
 * installed system, and typing exit (or Back, or the Exit button) returns to the Recovery screen. It is its
 * own screen, so the arrow keys belong to the shell and never to Setup's tabs.
 */
@Composable
fun CommandPromptScreen(c: BoxController) {
    val t = c.terminal
    var started by remember { mutableStateOf(false) }
    fun leave() { if (t.running) t.stop() else c.go(Screen.SETUP) }
    BackHandler { leave() }
    // The shell ending, however it ends, is the way back.
    LaunchedEffect(t.running) { if (t.running) started = true else if (started) c.go(Screen.SETUP) }

    Column(Modifier.fillMaxSize().background(Night)) {
        Row(
            Modifier.fillMaxWidth().background(Deep).padding(horizontal = 14.dp, vertical = 6.dp),
            verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(10.dp),
        ) {
            LogoMark(22.dp)
            Text("Command Prompt", color = Mint, fontFamily = Vt, fontSize = 22.sp, letterSpacing = 1.sp)
            Text("type exit to return to Setup", color = Color(0xFF7FB5A5), fontFamily = Vt, fontSize = 18.sp, modifier = Modifier.weight(1f))
            Text(
                "Exit", color = Night, fontFamily = Vt, fontSize = 20.sp,
                modifier = Modifier.background(Mint).clickable { leave() }.padding(horizontal = 14.dp, vertical = 2.dp),
            )
        }
        Column(Modifier.weight(1f).fillMaxWidth().padding(8.dp).border(1.5.dp, Rule).padding(2.dp)) {
            TerminalPane(t, onTab = {}, modifier = Modifier.weight(1f).fillMaxWidth())
        }
    }
}
