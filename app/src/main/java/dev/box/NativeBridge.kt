package dev.box

import android.view.Surface

/**
 * Every call from the app into the compositor (libboxwl), in one place. The JNI symbol names in wayland/src/platform/android/mod.rs are
 * `Java_dev_box_NativeBridge_<name>`, so renaming an Activity never breaks the link; add a native here and there, nowhere else.
 * `handle` is what [nativeStart] returned and is valid until [nativeStop].
 */
object NativeBridge {
    init { System.loadLibrary("boxwl") }

    @JvmStatic external fun nativeStart(surface: Surface, socket: String, xkbRoot: String, width: Int, height: Int, scale: Int, fullscreen: Boolean): Long
    @JvmStatic external fun nativeStop(handle: Long)
    /** True while the compositor draws with the GPU (OpenGL ES), false on the CPU fallback. */
    @JvmStatic external fun nativeRenderer(handle: Long): Boolean
    @JvmStatic external fun nativeFps(handle: Long): Int
    @JvmStatic external fun nativeMotion(handle: Long, x: Float, y: Float)
    @JvmStatic external fun nativeButton(handle: Long, code: Int, pressed: Boolean)
    @JvmStatic external fun nativeAxis(handle: Long, dx: Float, dy: Float)
    @JvmStatic external fun nativeKey(handle: Long, code: Int, pressed: Boolean)
    @JvmStatic external fun nativeRelative(handle: Long, dx: Float, dy: Float)
    /** kind: 0 down, 1 motion, 2 up, 3 cancel (all points). */
    @JvmStatic external fun nativeTouch(handle: Long, kind: Int, slot: Int, x: Float, y: Float)
    @JvmStatic external fun nativeTouchFrame(handle: Long)
    /** True while a client has locked the pointer. */
    @JvmStatic external fun nativeLocked(handle: Long): Boolean
    @JvmStatic external fun nativeSetOutput(handle: Long, width: Int, height: Int, hz: Float)
}
