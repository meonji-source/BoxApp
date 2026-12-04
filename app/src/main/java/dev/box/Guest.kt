package dev.box

import android.content.Context
import java.io.File

/** Starts a shell command inside the installed system through proot. */
object Guest {
    fun rootfs(c: Context) = File(c.filesDir, "rootfs")

    fun proot(c: Context) = File(c.applicationInfo.nativeLibraryDir, "libproot.so")

    /** [env] entries are NAME=value, added to the guest's clean environment. */
    fun process(c: Context, command: String, options: List<String> = emptyList(), env: List<String> = emptyList()): ProcessBuilder {
        val root = rootfs(c)
        val libs = c.applicationInfo.nativeLibraryDir
        val tmp = File(c.cacheDir, "proot").apply { mkdirs() }
        // Android has no /dev/shm, and wlroots (labwc) makes its shm files there with shm_open().
        val shm = File(c.cacheDir, "shm").apply { mkdirs() }
        val gpu = if (File(root, "opt/turnip/icd.json").exists()) listOf("VK_ICD_FILENAMES=/opt/turnip/icd.json") else emptyList()
        val args = listOf(proot(c).path) + options +
            listOf("--link2symlink", "-0", "-r", root.path, "-w", "/root",
                "-b", "/dev", "-b", "$shm:/dev/shm", "-b", "/proc", "-b", "/sys", "-b", "$libs:/nb",
                "/usr/bin/env", "-i", "HOME=/root", "TERM=xterm", "PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin") +
            gpu + env + listOf("/bin/sh", "-c", command)
        return ProcessBuilder(args).redirectErrorStream(true).apply { environment()["PROOT_TMP_DIR"] = tmp.path }
    }

    /** An interactive shell for the in-app terminal: the argument list and environment to exec on a pty. */
    fun shell(c: Context): Pair<List<String>, List<String>> {
        val root = rootfs(c)
        val libs = c.applicationInfo.nativeLibraryDir
        val tmp = File(c.cacheDir, "proot").apply { mkdirs() }
        val shm = File(c.cacheDir, "shm").apply { mkdirs() }
        val gpu = if (File(root, "opt/turnip/icd.json").exists()) listOf("VK_ICD_FILENAMES=/opt/turnip/icd.json") else emptyList()
        val argv = listOf(proot(c).path, "--link2symlink", "-0", "-r", root.path, "-w", "/root",
            "-b", "/dev", "-b", "$shm:/dev/shm", "-b", "/proc", "-b", "/sys", "-b", "$libs:/nb",
            "/usr/bin/env", "-i", "HOME=/root", "TERM=xterm-256color", "COLORTERM=truecolor", "LANG=C.UTF-8",
            "SHELL=/bin/sh", "PS1=\\u@box:\\w# ", "PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin") +
            gpu + listOf("/bin/sh")
        return argv to listOf("PROOT_TMP_DIR=${tmp.path}", "PATH=/system/bin")
    }
}
