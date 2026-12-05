package dev.box

import android.accessibilityservice.AccessibilityService
import android.content.ComponentName
import android.content.Context
import android.provider.Settings
import android.view.KeyEvent
import android.view.accessibility.AccessibilityEvent

/**
 * Lets the desktop receive keys that Android keeps for itself, such as Alt+Tab and the Windows (Meta) key.
 *
 * Android offers every key to the enabled accessibility services before it acts on it, and a service can consume
 * the key. This service does that only while a Box desktop window has the focus; at any other time every key goes
 * on to Android untouched. It reads no screen content and sends nothing anywhere (see res/xml/key_grab_service.xml).
 */
class KeyGrabService : AccessibilityService() {
    override fun onAccessibilityEvent(event: AccessibilityEvent?) {}
    override fun onInterrupt() {}
    override fun onKeyEvent(event: KeyEvent): Boolean = WaylandActivity.grabKey(event)

    companion object {
        /** Whether the user has turned the service on in Android's Accessibility settings. */
        fun enabled(context: Context): Boolean {
            val list = Settings.Secure.getString(context.contentResolver, Settings.Secure.ENABLED_ACCESSIBILITY_SERVICES) ?: return false
            val me = ComponentName(context, KeyGrabService::class.java)
            return list.split(':').any { it.equals(me.flattenToString(), true) || it.equals(me.flattenToShortString(), true) }
        }
    }
}
