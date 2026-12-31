package com.smartremote.lan

import android.os.SystemClock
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

// Ownership can move from the drawer to the computer keyboard without
// synthesizing another key-up/key-down pair (especially important for Win).
internal class InputModifiers {
    var pending by mutableStateOf(emptySet<Int>())
    var locks by mutableStateOf(emptySet<Int>())
}

// The receiver captures the epoch at gesture start. Never read a newer epoch
// on up/cancel or a late IME commit could operate a different window.
internal class RemoteInput(
    private val emit: (Long, Int, Int, Int, Int, Int) -> Unit,
    private val epoch: Long,
    enabled: Boolean,
    val surface: DesktopSurface,
    modifiers: InputModifiers = InputModifiers(),
    private val submit: ((Long, String) -> Boolean)? = null
) {
    var enabled = enabled
        private set
    var held = 0
        private set
    var pointerDrag: PointerDrag? = null
    var pointerTap: PointerTap? = null
        private set

    fun tapPointer(at: Offset, time: Long) {
        // Send the press immediately. Modified clicks must also release their
        // keys immediately, so only a plain tap can continue as a drag.
        if (pending.isNotEmpty() || locks.isNotEmpty()) click(1)
        else if (down(1)) pointerTap = PointerTap(at, time)
    }

    fun finishTap() {
        if (pointerTap == null) return
        pointerTap = null
        up(1)
    }

    fun continueTap(at: Offset, time: Long, radius: Float): Boolean {
        if (pointerTap?.matches(at, time, radius) != true) {
            finishTap()
            return false
        }
        pointerTap = null
        return true
    }
    private var tracking = false
    var interrupted = false
        private set

    // Compose dispatches pointers on different sibling controls independently.
    // A second finger landing on the mouse during a pinch must not click there.
    fun claimSurface(): Boolean {
        finishTap()
        interrupted = tracking
        if (tracking) return false
        tracking = true
        return true
    }

    fun leaveSurface() { tracking = false }

    // A single tap is pending until a real key, click, drag or wheel event.
    // A double tap owns an actual remote key down until unlocked or fenced.
    private var pending by modifiers::pending
    private var locks by modifiers::locks
    private var lastModifier = 0
    private var lastTapMs = 0L
    private var dragModifiers: Set<Int> = emptySet()
    var dismissKeys: (() -> Unit)? = null
    var beforeKey: ((Int) -> Boolean)? = null

    fun active(vk: Int) = enabled && (vk in pending || vk in locks)
    fun locked(vk: Int) = enabled && vk in locks

    fun retire() {
        // On an epoch change the model has already fenced the native queue.
        enabled = false
        pointerDrag = null
        pointerTap = null
        beforeKey = null
        dismissKeys = null
    }

    fun endTool(keepModifiers: Boolean = false) {
        if (held != 0) up(held)
        if (!keepModifiers) clearModifiers()
        retire()
    }

    fun clearOneShot() {
        if (!enabled) return
        pending = emptySet()
        lastModifier = 0
    }

    fun clearModifiers() {
        if (!enabled) return
        clearOneShot()
        locks.toList().asReversed().forEach { key(6, it) }
        locks = emptySet()
    }

    fun commit(line: String): Boolean {
        if (!enabled || !validLine(line) || submit == null) return false
        // Windows rejects Unicode while any injected key is down.
        clearModifiers()
        return submit.invoke(epoch, line)
    }

    private fun key(action: Int, vk: Int) {
        if (!enabled) return
        val extended = vk in 33..40 || vk in 45..46 || vk in 91..93 ||
            vk == 44 || vk == 111 || vk == 144
        emit(epoch, action, vk, 0, 0, if (extended) 1 else 0)
    }

    fun keyTap(vk: Int) = tapAt(vk, System.nanoTime() / 1_000_000L)

    internal fun tapAt(vk: Int, nowMs: Long) {
        if (!enabled || vk !in 8..254) return
        finishTap()
        if (vk != Shift && vk != Ctrl && vk != Alt && vk != Win) {
            chord(listOf(vk))
            return
        }
        if (vk in dragModifiers) return
        when {
            vk in locks -> {
                key(6, vk)
                locks = locks - vk
            }
            vk in pending && lastModifier == vk && nowMs - lastTapMs in 0..430L -> {
                pending = pending - vk
                key(5, vk)
                locks = locks + vk
                clearOneShot()
                dismissKeys?.invoke()
                return
            }
            vk in pending -> pending = pending - vk
            else -> pending = pending + vk
        }
        lastModifier = if (vk in pending) vk else 0
        lastTapMs = nowMs
    }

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
        finishTap()
        if (!enabled || held != 0) return false
        dragModifiers = pending
        dragModifiers.forEach { key(5, it) }
        clearOneShot()
        dismissKeys?.invoke()
        held = button
        send(2, button)
        return true
    }

    fun up(button: Int) {
        if (held != button) return
        held = 0
        send(3, button)
        dragModifiers.toList().asReversed().forEach { key(6, it) }
        dragModifiers = emptySet()
    }

    fun wheel(steps: Int) = wheelDelta(steps.coerceIn(-20, 20) * 120)
    fun wheelDelta(delta: Int) {
        if (!enabled || delta == 0) return
        val modifiers = pending.toList()
        clearOneShot()
        modifiers.forEach { key(5, it) }
        send(4, wheel = delta.coerceIn(-2400, 2400))
        modifiers.asReversed().forEach { key(6, it) }
    }
    fun click(button: Int) {
        if (down(button)) up(button)
    }

    fun chord(keys: List<Int>) {
        if (!enabled || keys.isEmpty() || keys.any { it !in 8..254 }) return
        finishTap()
        if (beforeKey?.invoke(keys.last()) == false) return
        // Do not lift a locked Ctrl at the end of e.g. the Save shortcut.
        val stroke = (pending + keys).filterNot { it in locks || it in dragModifiers }
        clearOneShot()
        stroke.forEach { key(5, it) }
        stroke.asReversed().forEach { key(6, it) }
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

// Fixed controls under the portrait touchpad. The independent, movable
// pointer controls in landscape have a separate gesture owner in Mouse.kt.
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
        val tap = input.pointerTap
        val start = if (tap == null) awaitFirstDown() else {
            var next: PointerInputChange? = null
            try {
                next = withTimeoutOrNull(tap.remaining(SystemClock.uptimeMillis())) { awaitFirstDown() }
            } finally {
                if (next == null) input.finishTap()
            }
            next ?: return@awaitEachGesture
        }
        val w = (size.width - 1).coerceAtLeast(1).toFloat()
        val h = (size.height - 1).coerceAtLeast(1).toFloat()
        fun at(p: Offset) = surface.view.desktop(p.x.coerceIn(0f, w) / w, p.y.coerceIn(0f, h) / h)!!
        fun outside(p: Offset) = p.x < 0f || p.y < 0f || p.x >= size.width || p.y >= size.height
        if (outside(start.position)) {
            input.finishTap()
            return@awaitEachGesture
        }
        // The left button owns both down and up. This finger may only move
        // the cursor, never synthesize a click, a pinch or another press.
        val drag = input.pointerDrag
        if (mode == Mode.Pointer && drag != null) {
            start.consume()
            drag.trackOnDesktop()
            while (input.pointerDrag === drag && !input.interrupted) {
                val change = awaitPointerEvent().changes.singleOrNull() ?: break
                if (change.id != start.id || change.isConsumed) break
                drag.move(change.position - start.position, change.positionChange(), button = false)
                change.consume()
                if (!change.pressed) break
            }
            return@awaitEachGesture
        }
        val slop = viewConfiguration.touchSlop
        val stroke = StrokeGate.desktop(mode, slop, viewConfiguration.longPressTimeoutMillis)
        val wheel = Scroll(input, 20.dp.toPx())
        var pair: FingerPair? = null
        var other: PointerId? = null
        var a = start.position
        var b = Offset.Zero
        val joined = mode == Mode.Pointer && input.continueTap(start.position, start.uptimeMillis, 32.dp.toPx())
        var allowTap = input.held == 0
        var dragging = joined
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
                    if (joined && stroke.tap(elapsed) && !outside(a)) {
                        // Two stationary contacts remain a normal double click.
                        input.up(1)
                        input.click(1)
                    } else if (allowTap) {
                        if (mode == Mode.Direct) {
                            val button = stroke.directClick(elapsed)
                            if (button != 0) {
                                input.move(at(start.position))
                                input.click(button)
                            }
                        } else if (relative && stroke.tap(elapsed)) {
                            if (mode == Mode.Pointer) input.tapPointer(a, first.uptimeMillis)
                            else input.click(1)
                        }
                    }
                    break
                }
                if (!moving) {
                    // A stationary hold must precede the first movement. The
                    // finally block releases only a button owned by this stroke.
                    // A short selection can arrive as DOWN followed by UP
                    // with a final displacement, without an intermediate MOVE.
                    dragging = joined || ((!done || mode == Mode.Pointer) && allowTap &&
                        stroke.beginDrag(input, mode, at(start.position)))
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
        !ui.direct && ui.buttons -> MouseKeys(input, ui, windowWidth)
    }
}
