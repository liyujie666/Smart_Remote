package com.smartremote.lan

import android.content.Context
import android.os.SystemClock
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.snap
import androidx.compose.animation.core.tween
import androidx.compose.foundation.*
import androidx.compose.foundation.gestures.*
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.*
import androidx.compose.ui.graphics.*
import androidx.compose.ui.graphics.drawscope.*
import androidx.compose.ui.graphics.vector.PathParser
import androidx.compose.ui.hapticfeedback.HapticFeedbackType
import androidx.compose.ui.input.pointer.*
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalHapticFeedback
import androidx.compose.ui.platform.LocalLayoutDirection
import androidx.compose.ui.semantics.*
import androidx.compose.ui.unit.*
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.collectLatest
import kotlinx.coroutines.flow.drop
import kotlin.math.abs
import kotlin.math.roundToInt

private val Smoke = Color(0x99101010)
private val PointerDisc = Color(0x59000000) // 65% transparent black.
private val PointerAccent = Color(0xFF65C6FF)

@Composable
private fun Wheel(modifier: Modifier) {
    Canvas(modifier) {
        scale(minOf(size.width / 28f, size.height / 64f), pivot = Offset.Zero) {
            val stroke = Stroke(2.3f, cap = StrokeCap.Round, join = StrokeJoin.Round)
            val arrows = PathParser().parsePathString("M8.5 11L14 6L19.5 11M8.5 53L14 58L19.5 53").toPath()
            drawPath(arrows, Color.White, style = stroke)
            for (i in -2..2) {
                val y = 32f + 5f * i
                val d = kotlin.math.abs(i)
                drawLine(Color.White.copy(alpha = 1f - d * .25f), Offset(6f + d * 2, y),
                    Offset(22f - d * 2, y), 3f - d * .3f, StrokeCap.Round)
            }
        }
    }
}

@Composable
internal fun BoxScope.DesktopCursor(surface: DesktopSurface, persistent: Boolean, visibleHeight: Float,
                                    shape: RemoteCursor) {
    // The host only reports shape. Keep the hot spot tied to immediate local motion.
    var recent by remember(surface, persistent) { mutableStateOf(false) }
    LaunchedEffect(surface, persistent) {
        if (!persistent) snapshotFlow { surface.motion }.drop(1).collectLatest {
            recent = true
            delay(950)
            recent = false
        }
    }
    if (!persistent && !recent) return
    val path = remember(shape) { PathParser().parsePathString(shape.path).toPath() }
    Canvas(Modifier.matchParentSize()) {
        val tip = surface.view.aboveKeyboard(surface.cursor, visibleHeight).screen(surface.cursor)
        val tx = tip.x.coerceIn(0f, 1f) * (size.width - 1)
        val ty = tip.y.coerceIn(0f, 1f) * (size.height - 1)
        translate(tx, ty) {
            val factor = 21.dp.toPx() / 28f
            // Only flip asymmetric cursors near the edges. A reflected diagonal
            // resize handle would indicate the wrong direction.
            scale(if (shape.filled && tx + 26 * factor > size.width) -factor else factor,
                if (shape.filled && ty + 33 * factor > size.height * visibleHeight) -factor else factor,
                Offset.Zero) {
                drawPath(path, Color.White, style = if (shape.filled) Fill
                    else Stroke(4.5f, cap = StrokeCap.Round, join = StrokeJoin.Round))
                drawPath(path, Color.Black, style = Stroke(2f, cap = StrokeCap.Round, join = StrokeJoin.Round))
            }
        }
    }
}

// The desktop is centered independently of the rails. A rail sitting in a
// black bar occupies no space in the image. Only subtract real overlap, and
// never reserve the left camera cutout on the right.
internal data class MouseInsets(val start: Dp, val end: Dp)

internal fun mouseInsets(window: Dp, image: Dp, startCutout: Dp, endCutout: Dp, collapsed: Boolean): MouseInsets {
    val bar = ((window - image) / 2).coerceAtLeast(0.dp)
    val rail = RailSize + RailMargin
    fun overlap(extent: Dp) = (extent - bar).coerceIn(0.dp, image / 2)
    return MouseInsets(
        overlap(startCutout + if (collapsed) 0.dp else rail),
        overlap(endCutout + if (collapsed) RailTabSize else rail)
    )
}

@Composable
private fun BoxWithConstraintsScope.railOverlap(window: Dp, collapsed: Boolean): MouseInsets {
    val cutout = WindowInsets.displayCutout.asPaddingValues()
    val direction = LocalLayoutDirection.current
    return mouseInsets(window, maxWidth, cutout.calculateStartPadding(direction),
        cutout.calculateEndPadding(direction), collapsed)
}

internal data class MouseKeyLayout(
    val start: Dp, val top: Dp, val diameter: Dp, val gap: Dp,
    val wheelEnd: Dp, val wheelWidth: Dp
)

internal fun mouseKeyLayout(width: Dp, height: Dp, insets: MouseInsets): MouseKeyLayout {
    val available = (width - insets.start - insets.end).coerceAtLeast(0.dp)
    val margin = minOf(6.dp, available * .08f)
    // Keep all three discs equal even in the single-row fallback for narrow videos.
    val diameter = minOf(if (height <= 340.dp) 46.dp else 50.dp, height * .65f,
        (available - margin * 2) * .30f)
    val wheel = diameter
    val room = (available - wheel - margin * 2).coerceAtLeast(0.dp)
    val gap = minOf(width * .12f, 80.dp, room - diameter * 2)
    val group = diameter * 2 + gap
    val start = ((width - group) / 2).coerceIn(insets.start, insets.start + (room - group).coerceAtLeast(0.dp))
    val top = (height * .72f - diameter / 2).coerceIn(0.dp, height - diameter)
    return MouseKeyLayout(start, top, diameter, gap, insets.end + margin, wheel)
}

@Composable
internal fun MouseKeys(input: RemoteInput, ui: SessionUi, windowWidth: Dp) {
    val context = LocalContext.current.applicationContext
    val prefs = remember(context) { context.getSharedPreferences("pointer-controls", Context.MODE_PRIVATE) }
    BoxWithConstraints(Modifier.fillMaxSize()) {
        val rails = railOverlap(windowWidth, ui.collapsed)
        val direction = LocalLayoutDirection.current
        val safe = WindowInsets.displayCutout.union(WindowInsets.systemGestures).asPaddingValues()
        val bar = ((windowWidth - maxWidth) / 2).coerceAtLeast(0.dp)
        val leftRail = if (direction == LayoutDirection.Ltr) rails.start else rails.end
        val rightRail = if (direction == LayoutDirection.Ltr) rails.end else rails.start
        val edges = MouseInsets(maxOf(leftRail, safe.calculateLeftPadding(direction) - bar),
            maxOf(rightRail, safe.calculateRightPadding(direction) - bar))
        val top = safe.calculateTopPadding() + 5.dp
        val bottom = safe.calculateBottomPadding() + 5.dp
        val free = maxHeight - top - bottom
        if (free <= 0.dp || maxWidth <= edges.start + edges.end) return@BoxWithConstraints
        val keys = mouseKeyLayout(maxWidth, free, edges)
        val margin = keys.wheelEnd - edges.end
        val layout = with(LocalDensity.current) {
            val frame = Rect((edges.start + margin).toPx(), top.toPx(),
                (maxWidth - edges.end - margin).toPx(), (maxHeight - bottom).toPx())
            val diameter = keys.diameter.toPx()
            // Reserve the full sweep for collision checks. Only the resting
            // disc accepts a down, so the hidden track never blocks the desktop.
            val sweep = minOf(free, maxOf(keys.diameter * 1.45f, minOf(154.dp, free * .44f + 10.dp)))
            val slider = Size(keys.wheelWidth.toPx(), sweep.toPx())
            val gap = minOf(6.dp.toPx(), (frame.width - slider.width - diameter * 2) / 3f).coerceAtLeast(0f)
            PointerLayout(Size(maxWidth.toPx(), maxHeight.toPx()), frame, diameter, slider, gap)
        }
        val centers = remember(layout, prefs) {
            val saved = PointerControl.entries.associateWith { key ->
                Offset(prefs.getFloat(key.name + ".x", -1f), prefs.getFloat(key.name + ".y", -1f))
            }
            mutableStateMapOf<PointerControl, Offset>().apply { putAll(layout.restore(saved)) }
        }
        for (key in PointerControl.entries) {
            PointerPad(key, input, layout, centers, ui.menu == Menu.PointerLayout) { point ->
                prefs.edit().putFloat(key.name + ".x", point.x).putFloat(key.name + ".y", point.y).apply()
            }
        }
    }
}

@Composable
private fun PointerPad(key: PointerControl, input: RemoteInput, layout: PointerLayout,
                       centers: MutableMap<PointerControl, Offset>, editing: Boolean, save: (Offset) -> Unit) {
    val haptic = LocalHapticFeedback.current
    val diameter = with(LocalDensity.current) { layout.diameter.toDp() }
    val travel = ((layout.wheel.height - layout.diameter) * .5f).coerceAtLeast(1f)
    val wheel = key == PointerControl.Wheel
    var relocating by remember { mutableStateOf(false) }
    var pressed by remember { mutableStateOf(false) }
    var fraction by remember { mutableFloatStateOf(0f) }
    // The return animation affects paint only. Finger displacement determines
    // the rate, and the gesture loop stops sending immediately on release.
    val returning by animateFloatAsState(fraction, if (pressed) snap() else tween(130),
        label = "滚轮回中")
    Canvas(Modifier.absoluteOffset {
        val center = centers.getValue(key)
        IntOffset((center.x - layout.diameter / 2).roundToInt(), (center.y - layout.diameter / 2).roundToInt())
    }.size(diameter)
        .semantics {
            contentDescription = if (editing) "拖动调整${key.label}位置"
                else if (key == PointerControl.Left) "鼠标左键，按住拖选，也可用另一根手指移动光标"
                else if (wheel) "滚轮，拖得越远越快，松手停止，长按移位"
                else "鼠标${key.label}，轻点点击，滑动拖拽，长按移位"
            if (!editing && !wheel) onClick { input.click(key.button); input.enabled }
        }.pointerInput(input, layout, key, editing) {
            awaitEachGesture {
                val first = awaitFirstDown()
                first.consume()
                if ((!editing && !input.enabled) || !input.claimSurface()) return@awaitEachGesture
                val origin = centers.getValue(key)
                val slop = if (key == PointerControl.Right) viewConfiguration.touchSlop else 3.dp.toPx()
                val press = PointerPress(key, slop, editing)
                val left = if (press.mode == PointerPress.Mode.Drag) PointerDrag(input, layout.image, slop) else null
                val zoom = wheel && input.active(Ctrl)
                val slider = PointerSlider(travel, slop, zoom)
                var distance = Offset.Zero
                var ownsButton = false
                var placed = false
                try {
                    pressed = true
                    if (left != null && !left.start()) return@awaitEachGesture
                    while ((editing || input.enabled) && !input.interrupted) {
                        // Read a quiet hold inside the pointer scope. Cancellation or
                        // lifting a finger stops repeats without waiting for a timer.
                        val wait = when (press.mode) {
                            PointerPress.Mode.Waiting -> (first.uptimeMillis + RepositionMs - SystemClock.uptimeMillis()).coerceAtLeast(1L)
                            PointerPress.Mode.Scroll -> if (slider.fraction == 0f) null else 32L
                            else -> null
                        }
                        val event = if (wait == null) awaitPointerEvent()
                            else withTimeoutOrNull(wait) { awaitPointerEvent() }
                        if (input.interrupted || (!editing && !input.enabled)) break
                        val change = event?.changes?.singleOrNull()
                        if (event != null && (change == null || change.id != first.id || change.isConsumed)) break
                        val delta = change?.positionChange() ?: Offset.Zero
                        distance += delta
                        change?.consume()
                        val now = change?.uptimeMillis ?: SystemClock.uptimeMillis()
                        val elapsed = now - first.uptimeMillis
                        if (left != null) {
                            left.move(distance, delta, button = true)
                            if (change?.pressed != true) break
                            continue
                        }
                        if (change != null && !change.pressed) {
                            if (press.mode == PointerPress.Mode.Reposition) {
                                val center = centers.getValue(key)
                                if (center != origin) save(layout.normalized(center))
                                placed = true
                            } else if (!wheel && press.mode == PointerPress.Mode.Waiting &&
                                elapsed < RepositionMs && distance.getDistance() < slop) {
                                input.click(key.button)
                            }
                            break
                        }
                        when (press.update(distance, elapsed)) {
                            PointerPress.Mode.Waiting -> Unit
                            PointerPress.Mode.Cancel -> break
                            PointerPress.Mode.Reposition -> {
                                if (!relocating && !editing) {
                                    relocating = true
                                    haptic.performHapticFeedback(HapticFeedbackType.LongPress)
                                }
                                val center = layout.clamp(key, origin + distance)
                                if (layout.clear(key, center, centers)) centers[key] = center
                            }
                            PointerPress.Mode.Drag -> {
                                val movement = if (ownsButton) delta else distance
                                if (!ownsButton) {
                                    if (!input.down(key.button)) break
                                    ownsButton = true
                                }
                                input.relative(movement.x / layout.image.width, movement.y / layout.image.height)
                            }
                            PointerPress.Mode.Scroll -> {
                                if (input.active(Ctrl) != zoom) break
                                val amount = slider.update(distance.y, now)
                                fraction = slider.fraction
                                if (amount != 0) input.wheelDelta(amount)
                            }
                        }
                    }
                } finally {
                    left?.finish()
                    if (ownsButton) input.up(key.button)
                    if ((editing || relocating) && !placed) centers[key] = origin
                    relocating = false
                    pressed = false
                    fraction = 0f
                    input.leaveSurface()
                }
            }
        }) {
        val shift = if (wheel) travel * (if (pressed) fraction else returning) else 0f
        if (wheel && !editing && !relocating) wheelGuide(shift, travel)
        translate(top = shift) {
            val r = size.width * .5f
            drawCircle(PointerDisc, r)
            if (pressed) drawCircle(Color.Black.copy(alpha = .12f), r)
            val rim = if (editing || relocating) 2.dp.toPx() else .7.dp.toPx()
            drawCircle(if (editing || relocating || pressed) PointerAccent else Color.White.copy(alpha = .16f),
                r - rim / 2, style = Stroke(rim))
            mouseFace(key)
        }
    }
}

private fun DrawScope.wheelGuide(shift: Float, travel: Float) {
    val radius = size.width * .5f
    fun point(y: Float) = center + Offset(0f, y)
    if (shift == 0f) {
        drawCircle(PointerAccent, radius * .08f, point(-radius * 1.28f))
        drawCircle(PointerAccent, radius * .08f, point(radius * 1.28f))
        return
    }
    // Leave the area behind the translucent button clear of track markings.
    val guide = Color(0x8894A1B5)
    val stroke = 2.dp.toPx()
    if (shift - radius > -travel)
        drawLine(guide, point(-travel), point(shift - radius), stroke, StrokeCap.Round)
    if (shift + radius < travel)
        drawLine(guide, point(travel), point(shift + radius), stroke, StrokeCap.Round)
    if (abs(shift) > radius) {
        val edge = if (shift < 0f) shift + radius else shift - radius
        drawLine(PointerAccent, center, point(edge), stroke, StrokeCap.Round)
        drawCircle(Color.White, 3.2.dp.toPx())
        drawCircle(Color(0xFF8793A5), 2.5.dp.toPx())
    }
}

private fun DrawScope.mouseFace(key: PointerControl) {
    val d = size.width
    val body = Size(d * .38f, d * .56f)
    val top = center - Offset(body.width / 2, body.height / 2)
    val radius = CornerRadius(body.width / 2)
    val stroke = d * .028f
    val seam = top.y + body.height * .42f
    if (key != PointerControl.Wheel) {
        val edge = if (key == PointerControl.Left) top.x else center.x
        clipRect(edge, top.y, edge + body.width / 2, seam) {
            drawRoundRect(PointerAccent, top, body, radius)
        }
        drawLine(Color.White, Offset(center.x, top.y), Offset(center.x, seam), stroke)
    }
    drawRoundRect(Color.White, top, body, radius, style = Stroke(stroke))
    drawLine(Color.White, Offset(top.x, seam), Offset(top.x + body.width, seam), stroke)
    if (key == PointerControl.Wheel) {
        val pill = Size(d * .108f, d * .22f)
        drawRoundRect(PointerAccent, Offset(center.x - pill.width / 2, top.y - d * .038f),
            pill, CornerRadius(pill.width / 2))
    }
}

@Composable
internal fun FloatingMouse(input: RemoteInput, ui: SessionUi, windowWidth: Dp) {
    val mini = ui.preferences.mini
    val surface = input.surface
    // The finger follows the tip in screen coordinates. Clamp the body separately
    // so changing sides, folding and unfolding never disturb the hit position.
    BoxWithConstraints(Modifier.fillMaxSize()) {
        val width = constraints.maxWidth
        val height = constraints.maxHeight
        val small = maxHeight <= 340.dp
        val bodyW = if (mini) 44.dp else if (small) 126.dp else 132.dp
        val bodyH = if (mini) 44.dp else if (small) 88.dp else 94.dp
        val gap = with(LocalDensity.current) { 16.dp.toPx() }
        val rails = railOverlap(windowWidth, ui.collapsed)
        val inset = with(LocalDensity.current) { maxOf(rails.start, rails.end).toPx() }
        val tip = surface.view.screen(surface.cursor)
        val tx = tip.x.coerceIn(0f, 1f) * width
        val ty = tip.y.coerceIn(0f, 1f) * height
        val (w, h) = with(LocalDensity.current) { bodyW.toPx() to bodyH.toPx() }
        fun place(t: Float, box: Float, extent: Int, rail: Float = 0f): Int {
            val margin = minOf(rail, (extent - box).coerceAtLeast(0f) / 2)
            val offset = if (t + gap + box <= extent - margin) t + gap else t - gap - box
            return offset.coerceIn(margin, (extent - box - margin).coerceAtLeast(margin)).roundToInt()
        }
        val anchor = IntOffset(place(tx, w, width, inset), place(ty, h, height))
        Box(Modifier.offset { anchor }.size(bodyW, bodyH)
            .background(Smoke, RoundedCornerShape(22.dp))
            .semantics { contentDescription = if (mini) "展开虚拟鼠标" else "拖动虚拟鼠标，左键、滚轮、右键" }
            .pointerInput(input, mini, width, height, rails) {
                awaitEachGesture {
                    val start = awaitFirstDown()
                    fun area(p: Offset): MouseArea = when {
                        p.x < 0f || p.x >= size.width || p.y < 0f || p.y >= size.height -> MouseArea.Body
                        mini -> MouseArea.Expand
                        p.y >= size.height * .76f -> MouseArea.Body
                        p.y < 30.dp.toPx() && p.x > size.width - 30.dp.toPx() -> MouseArea.Fold
                        abs(p.x - size.width * .5f) < 17.dp.toPx() -> MouseArea.Wheel
                        p.x < size.width * .5f -> MouseArea.Left
                        else -> MouseArea.Right
                    }
                    val stroke = MouseStroke(input, area(start.position), width, height,
                        viewConfiguration.touchSlop * .45f, 14.dp.toPx())
                    start.consume()
                    if (!input.claimSurface()) return@awaitEachGesture
                    try {
                        while (true) {
                            val change = awaitPointerEvent().changes.singleOrNull() ?: break
                            if (change.isConsumed || change.id != start.id || input.interrupted) break
                            // Both positions are transformed to this frame's layout.
                            // Incremental movement never includes the body flipping sides.
                            val elapsed = change.uptimeMillis - start.uptimeMillis
                            stroke.move(change.positionChange(), elapsed)
                            change.consume()
                            if (!change.pressed) {
                                stroke.release(area(change.position), elapsed) { ui.preferences.mini = it }
                                break
                            }
                        }
                    } finally {
                        input.leaveSurface()
                    }
                }
            }) {
            if (mini) GlyphAtCenter()
            else {
                Row(Modifier.fillMaxWidth().fillMaxHeight(.76f), verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.SpaceEvenly) {
                    Text("左键", fontSize = 13.sp, color = Color.White)
                    Box(Modifier.width(34.dp).fillMaxHeight(), contentAlignment = Alignment.Center) {
                        Wheel(Modifier.size(28.dp, 64.dp))
                    }
                    Text("右键", fontSize = 13.sp, color = Color.White)
                }
                Box(Modifier.align(Alignment.BottomCenter).padding(bottom = 9.dp).size(34.dp, 3.dp)
                    .background(Color.White.copy(alpha = .5f), CircleShape))
                Box(Modifier.align(Alignment.TopEnd).size(26.dp).background(Smoke, CircleShape)
                    .semantics { onClick("收起虚拟鼠标") { ui.preferences.mini = true; true } }, contentAlignment = Alignment.Center) {
                    Glyph(Symbol.Close, Color.White, 14.dp)
                }
            }
        }
    }
}

@Composable
private fun BoxScope.GlyphAtCenter() {
    Box(Modifier.align(Alignment.Center)) { Glyph(Symbol.Mouse, Color.White, 24.dp) }
}
