package dev.box

import android.content.Context
import android.content.res.ColorStateList
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.RippleDrawable
import android.view.Gravity
import android.view.View
import android.widget.*

/** Small view builders on plain framework widgets (the app has no UI libraries). */
object Ui {
    val PAGE = Color.parseColor("#F2F3F7")
    val CARD = Color.WHITE
    val INK = Color.parseColor("#171A21")
    val MUTED = Color.parseColor("#5F6675")
    val ACCENT = Color.parseColor("#3457D5")
    val SOFT = Color.parseColor("#E8ECFB")
    val HEADER = Color.parseColor("#171A2B")
    val CONSOLE = Color.parseColor("#10131A")
    val CONSOLE_INK = Color.parseColor("#D7DEEA")

    fun Context.dp(v: Int) = (v * resources.displayMetrics.density).toInt()

    fun Context.rounded(color: Int, radius: Int = 14) = GradientDrawable().apply {
        setColor(color); cornerRadius = dp(radius).toFloat()
    }

    fun Context.text(s: String, size: Float = 14f, color: Int = INK, bold: Boolean = false) = TextView(this).apply {
        text = s; textSize = size; setTextColor(color)
        if (bold) setTypeface(typeface, Typeface.BOLD)
    }

    fun column(c: Context) = LinearLayout(c).apply { orientation = LinearLayout.VERTICAL }

    /** Full width, with a gap above. */
    fun LinearLayout.add(v: View, top: Int = 10) {
        addView(v, LinearLayout.LayoutParams(-1, -2).apply { topMargin = context.dp(top) })
    }

    fun Context.card(title: String, subtitle: String, content: LinearLayout.() -> Unit) = column(this).apply {
        background = rounded(CARD)
        setPadding(dp(16), dp(14), dp(16), dp(16))
        elevation = dp(1).toFloat()
        add(text(title, 18f, bold = true), 0)
        add(text(subtitle, 13f, MUTED), 2)
        content()
    }

    fun Context.button(label: String, primary: Boolean = false, onClick: () -> Unit) = Button(this).apply {
        text = label; isAllCaps = false; textSize = 14f; gravity = Gravity.CENTER
        stateListAnimator = null
        minHeight = dp(46); minimumHeight = dp(46)
        setPadding(dp(12), dp(6), dp(12), dp(6))
        setTextColor(if (primary) Color.WHITE else ACCENT)
        background = RippleDrawable(ColorStateList.valueOf(Color.parseColor("#33808080")),
            rounded(if (primary) ACCENT else SOFT, 10), null)
        setOnClickListener { onClick() }
    }

    /** Buttons side by side, sharing the width equally. */
    fun Context.row(vararg views: View) = LinearLayout(this).apply {
        views.forEachIndexed { i, v ->
            addView(v, LinearLayout.LayoutParams(0, -1, 1f).apply { if (i > 0) marginStart = dp(8) })
        }
    }

    fun Context.field(hintText: String, value: String = "") = EditText(this).apply {
        hint = hintText; setText(value); textSize = 14f
        setTextColor(INK); setHintTextColor(MUTED)
        setSingleLine()
        background = rounded(PAGE, 10)
        setPadding(dp(12), dp(12), dp(12), dp(12))
    }
}
