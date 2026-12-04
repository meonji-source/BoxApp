package dev.box

import android.app.ActivityManager
import android.content.Context
import android.os.Build
import android.os.StatFs
import java.io.File
import java.util.Locale

private fun gb(b: Long) = String.format(Locale.US, "%.1f GB", b / 1_073_741_824.0)

private fun size(b: Long) = if (b >= 1_073_741_824L) gb(b) else String.format(Locale.US, "%d MB", b / 1_048_576L)

/** Reads the device facts shown on the System Info screen. [rootfsBytes] is filled in later, it is slow to count. */
fun collectSysInfo(c: Context, rootfsBytes: Long?): SysInfo {
    val am = c.getSystemService(Context.ACTIVITY_SERVICE) as ActivityManager
    val mi = ActivityManager.MemoryInfo().also { am.getMemoryInfo(it) }
    val st = StatFs(c.filesDir.path)
    val dm = c.resources.displayMetrics
    val gpu = try { File("/sys/class/kgsl/kgsl-3d0/gpu_model").readText().trim() } catch (e: Exception) { "" }
    val soc = if (Build.VERSION.SDK_INT >= 31) listOf(Build.SOC_MANUFACTURER, Build.SOC_MODEL).filter { it.isNotBlank() && it != "unknown" }.joinToString(" ") else ""
    val version = try { c.packageManager.getPackageInfo(c.packageName, 0).versionName ?: "" } catch (e: Exception) { "" }
    return SysInfo(
        model = listOf(Build.MANUFACTURER.replaceFirstChar { it.uppercase() }, Build.MODEL).joinToString(" "),
        soc = soc,
        android = "${Build.VERSION.RELEASE} (API ${Build.VERSION.SDK_INT})",
        kernel = (System.getProperty("os.version") ?: "") + " " + (Build.SUPPORTED_ABIS.firstOrNull() ?: ""),
        cores = Runtime.getRuntime().availableProcessors(),
        memory = "${gb(mi.totalMem)} · ${gb(mi.availMem)} free",
        storage = "${gb(st.totalBytes)} · ${gb(st.availableBytes)} free",
        display = "${dm.widthPixels} × ${dm.heightPixels} · ${dm.densityDpi} dpi",
        gpu = gpu,
        version = version,
        systemSize = rootfsBytes?.let { size(it) } ?: "",
        freeStorage = gb(st.availableBytes),
    )
}

/** The page as plain text, for bug reports. Versions and sizes only. */
fun sysInfoReport(i: SysInfo, h: Health): String = buildString {
    appendLine("Box ${i.version}")
    appendLine("Model: ${i.model}")
    if (i.soc.isNotEmpty()) appendLine("SoC: ${i.soc}")
    appendLine("Android: ${i.android}")
    appendLine("Kernel: ${i.kernel}")
    appendLine("CPU cores: ${i.cores}")
    appendLine("Memory: ${i.memory}")
    appendLine("Storage: ${i.storage}")
    appendLine("Display: ${i.display}")
    if (i.gpu.isNotEmpty()) appendLine("GPU: ${i.gpu}")
    appendLine("System: ${if (h.system) h.name + (if (i.systemSize.isNotEmpty()) " · " + i.systemSize else "") else "not installed"}")
    appendLine("Desktop: ${if (h.desktop) "installed" else "not installed"}")
    appendLine("Turnip: ${if (h.turnip.installed) h.turnip.version.ifEmpty { "custom build" } + " (" + h.turnip.source + ")" else "not installed"}")
    appendLine("Zink: ${if (h.zink.installed) h.zink.version.ifEmpty { "custom build" } + " (" + h.zink.source + ")" else "not installed"}")
}
