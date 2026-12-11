package dev.box

import android.accessibilityservice.AccessibilityService
import android.view.KeyEvent
import android.view.accessibility.AccessibilityEvent

/**
 * Receives every hardware key before Android's own shortcuts (Win, Alt+Tab, Alt+F4, ...) can act on it. While the Box window has
 * the focus the keys go to the desktop and are consumed; at any other time nothing is touched. It reads no text and sends nothing out.
 */
class BoxKeyService : AccessibilityService() {
    override fun onKeyEvent(event: KeyEvent): Boolean {
        val w = WaylandActivity.active ?: return false
        return runCatching { w.forwardKey(event) }.getOrDefault(false)
    }
    override fun onAccessibilityEvent(event: AccessibilityEvent?) {}
    override fun onInterrupt() {}
}
