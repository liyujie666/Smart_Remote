package com.smartremote.lan

import androidx.compose.ui.geometry.Offset
import kotlin.math.abs

internal const val TapMs = 280L

/** Once motion wins, neither stopping nor returning to the origin can produce a tap. */
internal class StrokeGate(private val radius: Float, private val holdMs: Long = Long.MAX_VALUE) {
    var moving = false
        private set
    var heldBeforeMove = false
        private set
    private var steady = true

    fun update(distance: Offset, elapsed: Long) {
        if (moving) return
        val length = distance.getDistance()
        if (elapsed < holdMs && length > radius * .6f) steady = false
        if (length > radius) {
            moving = true
            heldBeforeMove = steady && elapsed >= holdMs
        }
    }

    fun beginDrag(input: RemoteInput, mode: Mode, origin: Point): Boolean {
        if (!heldBeforeMove || mode == Mode.Pan || input.held != 0) return false
        // Pointer and pad grab at the current cursor, never at the finger.
        if (mode == Mode.Direct) input.move(origin)
        return input.down(1)
    }

    fun tap(elapsed: Long) = !moving && elapsed in 0..TapMs

    fun directClick(elapsed: Long): Int = when {
        tap(elapsed) -> 1
        !moving && steady && elapsed >= holdMs -> 2
        else -> 0
    }
}

/** All coordinates are relative to the same, fixed desktop or touchpad. */
internal class FingerPair(
    private val first: Offset, private val second: Offset,
    private val slop: Float, delay: Long, private val mode: Mode = Mode.Pointer
) {
    private enum class Motion { Pending, Scroll, Transform }
    private var motion = if (mode.relative) Motion.Pending else Motion.Transform
    private val initialSpan = (first - second).getDistance()
    private var span = initialSpan
    private var zooming = false
    private var panning = false
    var canTap = delay in 0L..160L
        private set
    var center = (first + second) / 2f
        private set
    var pan = Offset.Zero
        private set
    var zoom = 1f
        private set
    var scroll = 0f
        private set

    fun update(a: Offset, b: Offset) {
        val da = a - first
        val db = b - second
        val total = (da + db) / 2f
        val nextCenter = (a + b) / 2f
        val nextSpan = (a - b).getDistance()
        if (maxOf(da.getDistance(), db.getDistance()) > slop * .6f) canTap = false

        // Commit to one action until both fingers lift. In particular, the
        // small span changes of a two-finger scroll must never zoom the image.
        val spread = abs(nextSpan - initialSpan)
        if (motion == Motion.Pending) {
            val vertical = abs(total.y)
            motion = when {
                da.y * db.y > 0f && minOf(abs(da.y), abs(db.y)) > slop * .5f &&
                    vertical > maxOf(slop, abs(total.x), spread) -> Motion.Scroll
                spread > slop || abs(total.x) > maxOf(slop, vertical) -> Motion.Transform
                else -> return
            }
        }

        if (motion == Motion.Scroll) {
            scroll = nextCenter.y - center.y
        } else if (mode != Mode.Pad) {
            pan = when {
                panning -> nextCenter - center
                total.getDistance() > slop -> total.also { panning = true }
                else -> Offset.Zero
            }
            zoom = when {
                minOf(span, nextSpan) < slop * 2f -> 1f
                zooming -> nextSpan / span
                spread > slop -> {
                    zooming = true
                    nextSpan / maxOf(initialSpan, slop * 2f)
                }
                else -> 1f
            }
        }
        if (zooming || panning || motion == Motion.Scroll) canTap = false
        span = nextSpan
        center = nextCenter
    }
}

internal enum class MouseArea { Body, Left, Right, Wheel, Fold, Expand }

/** The floating mouse only ever clicks on a short, stationary release in the
 * original key. No movement path, including after a long hold, can press it. */
internal class MouseStroke(
    private val input: RemoteInput, private val area: MouseArea,
    private val width: Int, private val height: Int, slop: Float, wheelStep: Float
) {
    private val gate = StrokeGate(slop)
    private val wheel = Scroll(input, wheelStep)
    private var total = Offset.Zero
    private var scrolling = false

    fun move(delta: Offset, elapsed: Long) {
        if (delta == Offset.Zero) return
        val moving = gate.moving
        total += delta
        gate.update(total, elapsed)
        if (!gate.moving) return
        if (!moving) scrolling = area == MouseArea.Wheel && abs(total.y) > abs(total.x)
        val shift = if (moving) delta else total
        if (scrolling) wheel.add(shift.y)
        else input.relative(shift.x / width, shift.y / height)
    }

    fun release(end: MouseArea, elapsed: Long, fold: (Boolean) -> Unit) {
        if (area != end || !gate.tap(elapsed)) return
        when (area) {
            MouseArea.Left -> input.click(1)
            MouseArea.Right -> input.click(2)
            MouseArea.Fold -> fold(true)
            MouseArea.Expand -> fold(false)
            else -> Unit
        }
    }
}
