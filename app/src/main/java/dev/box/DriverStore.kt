package dev.box

import android.content.Context
import org.json.JSONObject
import java.io.File
import java.io.InputStream

/** The two GPU drivers, installed and updated separately. */
enum class Driver(val key: String, val title: String, val subtitle: String, val marker: String, val dir: String) {
    TURNIP("turnip", "Turnip", "Vulkan on the Adreno 825", "opt/turnip/icd.json", "opt/turnip"),
    ZINK("zink", "Zink", "OpenGL on top of Vulkan", "opt/mesa/lib/libEGL.so.1", "opt/mesa");

    companion object {
        fun of(key: String?): Driver? = values().firstOrNull { it.key == key }
    }
}

/** What is installed in the system for one driver. [source] is bundled, file, link or unknown. */
data class Part(val installed: Boolean = false, val version: String = "", val source: String = "", val at: Long = 0L)

/** A copy of a driver shipped inside the APK (assets/drivers, put there by CI). */
data class Bundled(val version: String, val file: String)

object DriverStore {
    /** Libraries both drivers need inside the Alpine system. */
    const val ALPINE_PACKAGES = "vulkan-loader vulkan-tools wayland-libs-client wayland-libs-egl libdrm " +
        "mesa-egl mesa-gles mesa-dri-gallium libstdc++ zstd-libs expat zlib spirv-tools"

    /** The same libraries inside the Ubuntu system (the drivers' own are in the archives). */
    const val UBUNTU_PACKAGES = "libvulkan1 vulkan-tools libwayland-client0 libwayland-server0 libwayland-egl1 libdrm2 " +
        "libstdc++6 libgcc-s1 libzstd1 libexpat1 zlib1g libffi8 libelf1t64 spirv-tools"

    /** [glibc]: the build for a glibc system (Ubuntu); the default is the musl one (Alpine). Both are in the APK when CI had them. */
    fun bundled(c: Context, d: Driver, glibc: Boolean = false): Bundled? {
        return try {
            val text = c.assets.open("drivers/drivers.json").bufferedReader().use { it.readText() }
            val o = JSONObject(text).optJSONObject(d.key + if (glibc) "-glibc" else "") ?: return null
            val file = o.getString("file")
            c.assets.open("drivers/$file").close()
            Bundled(o.optString("version", ""), file)
        } catch (e: Exception) {
            null
        }
    }

    fun open(c: Context, b: Bundled): InputStream = c.assets.open("drivers/${b.file}")

    private fun record(root: File, d: Driver) = File(root, "${d.dir}/box.json")

    fun read(root: File, d: Driver): Part {
        if (!File(root, d.marker).exists()) return Part()
        return try {
            val o = JSONObject(record(root, d).readText())
            Part(true, o.optString("version", ""), o.optString("source", "unknown"), o.optLong("at", 0L))
        } catch (e: Exception) {
            Part(true, "", "unknown", 0L)
        }
    }

    fun write(root: File, d: Driver, version: String, source: String) {
        val o = JSONObject().put("version", version).put("source", source).put("at", System.currentTimeMillis())
        record(root, d).writeText(o.toString())
    }
}
