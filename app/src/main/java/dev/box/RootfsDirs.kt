package dev.box

import java.io.File
import java.io.IOException
import java.nio.file.Files
import java.nio.file.LinkOption
import java.nio.file.StandardCopyOption

/** Directory handling for the rootfs. One lock, so installs and recovery never interleave. */
object RootfsDirs {
    /** Recursive delete that removes symlinks themselves and never follows them. */
    fun deleteTree(f: File) {
        val path = f.toPath()
        if (Files.isDirectory(path, LinkOption.NOFOLLOW_LINKS)) {
            // Guest images may ship read-only directories; their entries can't be removed until writable.
            f.setReadable(true); f.setWritable(true); f.setExecutable(true)
            val children = f.listFiles() ?: throw IOException("Cannot list $f")
            children.forEach(::deleteTree)
        }
        Files.deleteIfExists(path)
    }

    /**
     * Builds a new tree next to [target] using [fill], then swaps it in.
     * If [fill] throws, [target] is left as it was.
     */
    @Synchronized
    fun replace(target: File, fill: (File) -> Unit) {
        recover(target)
        val staging = File(target.path + ".new")
        val old = File(target.path + ".old")
        deleteTree(staging)
        if (!staging.mkdirs()) throw IOException("Cannot create $staging")
        try {
            fill(staging)
            deleteTree(old)
            if (target.exists()) move(target, old)
            try {
                move(staging, target)
            } catch (e: Throwable) {
                recover(target)
                throw e
            }
        } catch (e: Throwable) {
            runCatching { deleteTree(staging) }
            throw e
        }
        runCatching { deleteTree(old) } // the new tree is already in place; leftovers are retried next time
    }

    /** Restores the previous tree if the app was killed in the middle of a swap. */
    @Synchronized
    fun recover(target: File) {
        val old = File(target.path + ".old")
        if (!target.exists() && old.exists()) move(old, target)
    }

    private fun move(from: File, to: File) {
        Files.move(from.toPath(), to.toPath(), StandardCopyOption.ATOMIC_MOVE)
    }
}
