package dev.box

import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue

/** What is installed, read from the system's files. */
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
    val ready get() = system && desktop
    val installedCount get() = listOf(system, desktop, turnip.installed, zink.installed).count { it }
}

data class Svc(val name: String, val active: String, val sub: String, val description: String)

/** Read from the device, shown on the System Info screen and the launch screen. */
data class SysInfo(
    val model: String = "",
    val soc: String = "",
    val android: String = "",
    val kernel: String = "",
    val cores: Int = 0,
    val memory: String = "",
    val storage: String = "",
    val display: String = "",
    val gpu: String = "",
    val version: String = "",
    val systemSize: String = "",
    val freeStorage: String = "",
)

/** The launch screen runs first and boots the desktop; Setup opens only when asked for, or when nothing can boot. */
enum class Screen { LAUNCH, SETUP, INSTALLER, DIAGNOSTICS, PROMPT }

/** Where the installer gets the Linux system from. */
enum class InstallSource { ALPINE, UBUNTU, FILE, LINK }

/** The desktop the installer sets up. Minimal is always installed; KDE comes on top of it and is what starts when chosen. */
enum class DesktopKind { LABWC, KDE }

class BoxState {
    /** The tab Setup is on; kept here so coming back from Diagnostics or the Command Prompt lands on the same one. */
    var setupTab by mutableStateOf("")
    /** Where the installer boots from, chosen in Setup > Boot. */
    var bootSource by mutableStateOf(InstallSource.ALPINE)
    var screen by mutableStateOf(Screen.LAUNCH)
    var info by mutableStateOf(SysInfo())
    var services by mutableStateOf(emptyList<Svc>())
    var servicesOn by mutableStateOf(false)
    var log by mutableStateOf("")
    var busy by mutableStateOf(false)
    var status by mutableStateOf("")
    var step by mutableStateOf("")
    var progress by mutableFloatStateOf(-1f)   // -1: no known end
    var health by mutableStateOf(Health())
    var url by mutableStateOf("")
    /** Name of the image file chosen in the installer; empty until one is picked. */
    var mediaName by mutableStateOf("")
    /** How the last install ended: 0 running or not started, 1 finished, -1 failed. Set by the job, not guessed from the log. */
    var installResult by mutableIntStateOf(0)
    var driverUrl by mutableStateOf("")
    /** Show the desktop's frames-per-second counter in the top-left corner (System Diagnostics > Graphics). */
    var fpsOverlay by mutableStateOf(false)
    var profile by mutableStateOf(Profile())
    /** True while a password is waiting to be applied; the password itself is never kept in the UI state. */
    var passwordSet by mutableStateOf(false)
    var verbose by mutableStateOf(false)
}

interface BoxController {
    val state: BoxState
    val terminal: TerminalSession
    val reduceMotion: Boolean
    fun usePreset(alpine: Boolean)
    fun installEverything()
    fun setProfile(p: Profile)
    fun setPassword(pw: String)
    /** Applies hostname, timezone, user and password to the installed system. */
    fun applyAccount()
    fun installSystem()
    /** The guided installer: opens it, leaves it for Setup, and picks the image file it installs from. */
    fun openInstaller()
    /** Boots the installer from an image, like starting from a USB stick. A file asks for the file first. */
    fun bootFromImage(source: InstallSource)
    fun go(screen: Screen)
    fun copyLog()
    fun clearLog()
    fun closeInstaller()
    fun pickInstallMedia()
    /** Installs the system from [source], sets up the account, installs the desktop and the chosen GPU [drivers]. */
    fun runInstall(source: InstallSource, drivers: Set<Driver>, desktop: DesktopKind)
    /** Back to the start-up screen, which boots the desktop. */
    fun restart()
    fun pickSystemFile()
    fun installDesktop()
    fun installBundled(d: Driver)
    fun pickDriver(d: Driver)
    fun installDriverFromUrl(d: Driver)
    fun openDriverPage()
    fun show(command: String, fullscreen: Boolean = false)
    fun showOpenGlTriangle()
    /** Types [command] into the terminal. */
    fun terminalRun(command: String)
    /** 0 probe, 1 seccomp trap speed, 2 proot syscall bench, 3 native vs proot, 4 Android EGL, 5 Android Vulkan, 6 zero-copy buffer test, 7 Linux buffer on Android, 8 seccomp path translation prototype. Output goes to the terminal. */
    fun diagnostics(kind: Int)
    fun testGpu()
    /** Turns the on-screen frame-rate counter on or off; the desktop picks it up when it runs. */
    fun toggleFpsOverlay()
    /** Runs one command in the installed system and logs its output (the test log in System Diagnostics). */
    fun runCheck(command: String)
    fun startDesktop()
    fun launchDone()
    fun closeBox()
    fun refreshInfo()
    fun copyReport()
    fun servicesToggle()
    fun servicesRefresh()
    fun serviceAction(verb: String, name: String)
}
