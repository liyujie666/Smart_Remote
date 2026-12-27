package com.smartremote.lan

import androidx.compose.foundation.gestures.*
import androidx.compose.foundation.layout.*
import androidx.compose.runtime.*
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.input.pointer.*
import androidx.compose.ui.semantics.*
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp

internal class DesktopSurface {
    private var viewport by mutableStateOf(Viewport())
    var view: Viewport
        get() = viewport
        set(value) {
            viewport = value
            // Keep the local target visible even when pinch or pan would
            // otherwise leave a subsequent button press outside the image.
            val tip = value.screen(cursor)
            if (tip.x !in 0f..1f || tip.y !in 0f..1f)
                cursor = value.desktop(tip.x.coerceIn(0f, 1f), tip.y.coerceIn(0f, 1f))!!
        }
    var cursor by mutableStateOf(Point())
    var motion by mutableIntStateOf(0)
    fun zoom(delta: Float) { view = view.adjust(view.scale + delta) }
}

// The receiver captures the epoch at gesture start. Never read a newer epoch
// on up/cancel or a late IME commit could operate a different window.
internal class RemoteInput(
    private val emit: (Long, Int, Int, Int, Int, Int) -> Unit,
    private val epoch: Long,
    enabled: Boolean,
    val surface: DesktopSurface,
    private val submit: ((Long, String) -> Boolean)? = null
) {
    var enabled = enabled
        private set
    var held = 0
        private set
    private var tracking = false
    var interrupted = false
        private set

    // Compose dispatches pointers on different sibling controls independently.
    // A second finger landing on the mouse during a pinch must not click there.
    fun claimSurface(): Boolean {
        interrupted = tracking
        if (tracking) return false
        tracking = true
        return true
    }

    fun leaveSurface() { tracking = false }

    fun retire() { enabled = false }

    fun commit(line: String): Boolean = enabled && validLine(line) && submit?.invoke(epoch, line) == true

    private fun send(action: Int, code: Int = 0, wheel: Int = 0) {
        if (!enabled) return
        val p = surface.cursor
        emit(epoch, action, code, p.wireX, p.wireY, wheel)
    }

    fun move(p: Point) {
        if (!enabled) return
        surface.cursor = p
        surface.motion++
        send(1)
    }

    fun relative(dx: Float, dy: Float) {
        if (!enabled) return
        val scale = surface.view.scale
        move(surface.cursor.moved(dx / scale, dy / scale))
        surface.view = surface.view.reveal(surface.cursor)
    }

    fun down(button: Int): Boolean {
        if (!enabled || held != 0) return false
        held = button
        send(2, button)
        return true
    }

    fun up(button: Int) {
        if (held != button) return
        held = 0
        send(3, button)
    }
    fun wheel(steps: Int) = send(4, wheel = steps.coerceIn(-20, 20) * 120)
    fun click(button: Int) {
        if (down(button)) up(button)
    }

    fun chord(keys: List<Int>) {
        if (!enabled) return
        fun key(action: Int, vk: Int) {
            val extended = vk == Win || vk in 33..40 || vk == 45 || vk == 46
            emit(epoch, action, vk, 0, 0, if (extended) 1 else 0)
        }
        keys.forEach { key(5, it) }
        keys.asReversed().forEach { key(6, it) }
    }
}

internal class Scroll(private val input: RemoteInput, private val step: Float) {
    private var remaining = 0f
    fun add(delta: Float) {
        remaining -= delta
        val count = (remaining / step).toInt()
        if (count != 0) {
            input.wheel(count)
            remaining %= step
        }
    }
}

internal fun Modifier.wheelInput(input: RemoteInput): Modifier = semantics {
    contentDescription = "滚轮，上下滑动"
}.pointerInput(input) {
    awaitEachGesture {
        val scroll = Scroll(input, 14.dp.toPx())
        val start = awaitFirstDown()
        start.consume()
        if (!input.claimSurface()) return@awaitEachGesture
        try {
            while (true) {
                val change = awaitPointerEvent().changes.singleOrNull() ?: break
                if (!change.pressed || change.isConsumed || input.interrupted) break
                scroll.add(change.positionChange().y)
                change.consume()
            }
        } finally {
            input.leaveSurface()
        }
    }
}

internal fun Modifier.mouseButton(input: RemoteInput, button: Int): Modifier = semantics {
    contentDescription = if (button == 1) "鼠标左键" else "鼠标右键"
    onClick { input.click(button); input.enabled }
}.pointerInput(input, button) {
    awaitEachGesture {
        val start = awaitFirstDown()
        start.consume()
        if (!input.claimSurface()) return@awaitEachGesture
        // A swipe starting on a key is not a mouse press. Short taps are
        // committed on release. A deliberate hold allows a second finger to drag.
        val tapped = try {
            withTimeoutOrNull(150L) {
                while (true) {
                    val change = awaitPointerEvent().changes.singleOrNull() ?: break
                    if (change.id != start.id || change.isConsumed ||
                        (change.position - start.position).getDistance() > viewConfiguration.touchSlop) break
                    change.consume()
                    if (!change.pressed) return@withTimeoutOrNull true
                }
                false
            }
        } finally {
            input.leaveSurface()
        }
        if (input.interrupted) return@awaitEachGesture
        if (tapped == true) input.click(button)
        if (tapped == null && input.down(button)) {
            try {
                waitForUpOrCancellation()?.consume()
            } finally {
                input.up(button)
            }
        }
    }
}

internal enum class Mode(val relative: Boolean = false) { Direct, Pointer(true), Pan, Pad(true) }

// This modifier lives inside the video rectangle or the portrait trackpad.
// A single owner handles each contact through up, multi-touch, or cancellation.
internal fun Modifier.gestures(input: RemoteInput, mode: Mode): Modifier = pointerInput(input, mode) {
    val surface = input.surface
    val relative = mode.relative
    awaitEachGesture {
        val start = awaitFirstDown()
        val w = (size.width - 1).coerceAtLeast(1).toFloat()
        val h = (size.height - 1).coerceAtLeast(1).toFloat()
        fun at(p: Offset) = surface.view.desktop(p.x.coerceIn(0f, w) / w, p.y.coerceIn(0f, h) / h)!!
        fun outside(p: Offset) = p.x < 0f || p.y < 0f || p.x >= size.width || p.y >= size.height
        if (outside(start.position)) return@awaitEachGesture
        val slop = viewConfiguration.touchSlop
        val stroke = StrokeGate(slop * .6f, maxOf(460L, viewConfiguration.longPressTimeoutMillis))
        val wheel = Scroll(input, 20.dp.toPx())
        var pair: FingerPair? = null
        var other: PointerId? = null
        var a = start.position
        var b = Offset.Zero
        var allowTap = input.held == 0
        var dragging = false
        var panning = false
        start.consume()
        if (!input.claimSurface()) return@awaitEachGesture
        try {
            while (true) {
                val changes = awaitPointerEvent().changes
                if (input.interrupted || changes.size > 2 || changes.any { it.isConsumed }) break
                val first = changes.firstOrNull { it.id == start.id }
                val second = changes.firstOrNull { it.id != start.id }
                val elapsed = changes.first().uptimeMillis - start.uptimeMillis
                if (input.held != 0 || changes.any { outside(it.position) }) allowTap = false
                if (first != null) a = first.position
                val distance = a - start.position
                val moving = stroke.moving
                stroke.update(distance, elapsed)
                if (second != null) {
                    if (dragging || (other != null && other != second.id)) break
                    b = second.position
                    if (pair == null) {
                        if (first?.pressed != true || !second.pressed) break
                        other = second.id
                        pair = FingerPair(a, b, slop, elapsed, mode)
                    }
                }
                changes.forEach { it.consume() }
                val done = changes.none { it.pressed }
                val two = pair
                if (two != null) {
                    val center = two.center
                    two.update(a, b)
                    if (done) {
                        if (relative && allowTap && stroke.tap(elapsed) && two.canTap) input.click(2)
                        break
                    }
                    // Never reinterpret a surviving finger as a fresh click,
                    // drag, or scroll after its partner lifts.
                    if (first?.pressed != true || second?.pressed != true) continue
                    if (two.scroll != 0f) wheel.add(two.scroll)
                    else if (two.zoom != 1f || two.pan != Offset.Zero) {
                        surface.view = surface.view.adjust(surface.view.scale * two.zoom,
                            Point(center.x / w, center.y / h), two.pan.x / w, two.pan.y / h)
                    }
                    continue
                }
                if (first == null) break
                if (!stroke.moving) {
                    if (!done) continue
                    if (allowTap) {
                        if (mode == Mode.Direct) {
                            val button = stroke.directClick(elapsed)
                            if (button != 0) {
                                input.move(at(start.position))
                                input.click(button)
                            }
                        } else if (relative && stroke.tap(elapsed)) input.click(1)
                    }
                    break
                }
                if (!moving) {
                    // A stationary hold must precede the first movement. The
                    // finally block releases only a button owned by this stroke.
                    dragging = !done && allowTap && stroke.beginDrag(input, mode, at(start.position))
                    panning = mode == Mode.Pan ||
                        (mode == Mode.Direct && !dragging && surface.view.scale > 1f)
                }
                val delta = if (moving) a - first.previousPosition else distance
                if (delta != Offset.Zero) {
                    when {
                        panning -> surface.view = surface.view.adjust(surface.view.scale, dx = delta.x / w, dy = delta.y / h)
                        relative -> input.relative(delta.x / w, delta.y / h)
                        else -> input.move(at(a))
                    }
                }
                if (done) break
            }
        } finally {
            input.leaveSurface()
            if (dragging) input.up(1)
        }
    }
}

@Composable
internal fun BoxScope.DesktopGestures(ui: SessionUi, state: LanState, input: RemoteInput, windowWidth: Dp) {
    val mode = when {
        !state.canOperate -> Mode.Pan
        ui.direct -> Mode.Direct
        ui.wide -> Mode.Pointer
        else -> Mode.Pan
    }
    Box(Modifier.matchParentSize().gestures(input, mode))
    if (!ui.wide || !state.canOperate) return
    when {
        ui.direct && ui.floating -> FloatingMouse(input, ui, windowWidth)
        !ui.direct && ui.buttons -> MouseKeys(input, ui.collapsed, windowWidth)
    }
}
