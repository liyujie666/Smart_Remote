package com.smartremote.lan

import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Rect
import androidx.compose.ui.geometry.Size
import kotlin.math.abs
import kotlin.math.pow

internal enum class PointerControl(val button: Int, val label: String) {
    Left(1, "左键"), Right(2, "右键"), Wheel(0, "滚轮")
}

internal const val RepositionMs = 450L

// An explicit left press belongs to the remote desktop until up, even if the
// finger rests on the button while another finger moves the cursor.
internal class PointerPress(private val control: PointerControl, private val slop: Float,
                            editing: Boolean = false) {
    enum class Mode { Waiting, Reposition, Drag, Scroll, Cancel }
    var mode = when {
        editing -> Mode.Reposition
        control == PointerControl.Left -> Mode.Drag
        else -> Mode.Waiting
    }
        private set

    fun update(distance: Offset, elapsed: Long): Mode {
        if (mode == Mode.Waiting) {
            mode = when {
                elapsed >= RepositionMs -> Mode.Reposition
                distance.getDistance() < slop -> Mode.Waiting
                control != PointerControl.Wheel -> Mode.Drag
                abs(distance.y) >= slop -> Mode.Scroll
                abs(distance.x) > 2 * slop -> Mode.Cancel
                else -> Mode.Waiting
            }
        }
        return mode
    }
}

// A second finger may be lifted and placed again to cross the whole desktop.
// Once it takes over, ignore the thumb's drift, including on button release.
internal class PointerDrag(private val input: RemoteInput, private val image: Size, private val slop: Float) {
    private var fromButton = true
    private var moving = false

    fun start(): Boolean {
        if (!input.down(1)) return false
        input.pointerDrag = this
        return true
    }

    fun trackOnDesktop() {
        fromButton = false
        moving = false
    }

    fun move(total: Offset, delta: Offset, button: Boolean) {
        if (input.pointerDrag !== this || input.interrupted || fromButton != button) return
        if (!moving && total.getDistance() < slop) return
        val shift = if (moving) delta else total
        moving = true
        if (shift != Offset.Zero) input.relative(shift.x / image.width, shift.y / image.height)
    }

    fun finish() {
        if (input.pointerDrag !== this) return
        input.pointerDrag = null
        input.up(1)
    }
}

// Start each stroke with one full detent so a short swipe also works in
// apps that accumulate partial wheel ticks. Sustain in thirds for precision,
// except Ctrl+wheel which generally changes zoom in discrete levels.
internal class PointerSlider(private val travel: Float, private val deadZone: Float,
                             private val zoom: Boolean) {
    var fraction = 0f
        private set
    private var last = 0L
    private var carry = 0f

    // Called on motion and while held off-centre. There is deliberately no
    // release/settle tick and no autonomous job that could outlive a gesture.
    fun update(displacement: Float, now: Long): Int {
        val prior = fraction
        fraction = if (abs(displacement) < deadZone) 0f
            else (displacement / travel.coerceAtLeast(1f)).coerceIn(-1f, 1f)
        val elapsed = (now - last).coerceIn(0L, 80L)
        last = now
        if (fraction == 0f) {
            carry = 0f
            return 0
        }
        val direction = if (fraction < 0) 1 else -1
        if (prior * fraction <= 0f) {
            carry = 0f
            return direction * 120
        }
        // Keep the first detent and Ctrl+zoom unchanged. Normal scrolling
        // sustains up to five full detents/s, still sent in thirds.
        val baseRate = .55f + ((if (zoom) 2.5f else 5f) - .55f) * abs(fraction).pow(1.45f)
        val rate = if (zoom) baseRate else baseRate * 3f
        carry += elapsed * rate / 1000f
        if (carry < 1f) return 0
        carry -= 1f
        return direction * if (zoom) 120 else 40
    }
}

// All three controls share one coordinate system inside the fitted desktop.
// Persist fractions of the image, never of its current cutout or toolbar.
internal data class PointerLayout(
    val image: Size, val bounds: Rect, val diameter: Float, val wheel: Size, val gap: Float
) {
    fun size(key: PointerControl) = if (key == PointerControl.Wheel) wheel else Size(diameter, diameter)

    fun normalized(center: Offset) = Offset(center.x / image.width, center.y / image.height)

    fun clamp(key: PointerControl, center: Offset): Offset {
        val item = size(key)
        val left = bounds.left + item.width / 2
        val top = bounds.top + item.height / 2
        return Offset(center.x.coerceIn(left, maxOf(left, bounds.right - item.width / 2)),
            center.y.coerceIn(top, maxOf(top, bounds.bottom - item.height / 2)))
    }

    fun clear(key: PointerControl, center: Offset, others: Map<PointerControl, Offset>): Boolean {
        val item = size(key)
        return others.none { (other, point) ->
            val extent = size(other)
            other != key && abs(center.x - point.x) < (item.width + extent.width) / 2 + gap &&
                abs(center.y - point.y) < (item.height + extent.height) / 2 + gap
        }
    }

    fun restore(saved: Map<PointerControl, Offset>): Map<PointerControl, Offset> {
        val wanted = PointerControl.entries.associateWith { key ->
            val value = saved[key]
            val center = if (value != null && value.x in 0f..1f && value.y in 0f..1f)
                Offset(value.x * image.width, value.y * image.height)
            else Offset(
                bounds.left + bounds.width * if (key == PointerControl.Left) .1f else .9f,
                bounds.top + bounds.height * if (key == PointerControl.Wheel) .39f else .77f
            )
            clamp(key, center)
        }
        if (wanted.all { (k, p) -> clear(k, p, wanted) }) return wanted

        // A change of aspect ratio or rail visibility can merge old positions.
        // Begin with a row that fits, then recover each saved location if safe.
        val result = mutableMapOf<PointerControl, Offset>()
        for (key in PointerControl.entries) {
            val x = when (key) {
                PointerControl.Left -> bounds.left + diameter / 2
                PointerControl.Right -> bounds.right - wheel.width - diameter / 2 - 1.5f * gap
                PointerControl.Wheel -> bounds.right - wheel.width / 2
            }
            result[key] = clamp(key, Offset(x, wanted.getValue(key).y))
        }
        for ((key, center) in wanted) if (clear(key, center, result)) result[key] = center
        return result
    }
}
