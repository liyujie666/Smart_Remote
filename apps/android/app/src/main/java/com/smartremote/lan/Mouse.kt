package com.smartremote.lan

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
import androidx.compose.ui.input.pointer.*
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalLayoutDirection
import androidx.compose.ui.semantics.*
import androidx.compose.ui.unit.*
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.collectLatest
import kotlinx.coroutines.flow.drop
import kotlin.math.abs
import kotlin.math.roundToInt

private val Smoke = Color(0x99101010)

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
internal fun BoxScope.DesktopCursor(surface: DesktopSurface, persistent: Boolean, visibleHeight: Float) {
    // SR/2 carries absolute input positions but no separate cursor image. The tip
    // is the exact local target, drawn above the video and mouse controls.
    var recent by remember(surface, persistent) { mutableStateOf(false) }
    LaunchedEffect(surface, persistent) {
        if (!persistent) snapshotFlow { surface.motion }.drop(1).collectLatest {
            recent = true
            delay(950)
            recent = false
        }
    }
    if (!persistent && !recent) return
    val arrow = remember {
        PathParser().parsePathString("M0 0L24 16L14 18L19 28L14 31L8 20L0 27Z").toPath()
    }
    Canvas(Modifier.matchParentSize()) {
        val tip = surface.view.aboveKeyboard(surface.cursor, visibleHeight).screen(surface.cursor)
        val tx = tip.x.coerceIn(0f, 1f) * (size.width - 1)
        val ty = tip.y.coerceIn(0f, 1f) * (size.height - 1)
        translate(tx, ty) {
            val factor = 21.dp.toPx() / 28f
            scale(if (tx + 26 * factor > size.width) -factor else factor,
                if (ty + 33 * factor > size.height * visibleHeight) -factor else factor, Offset.Zero) {
                drawPath(arrow, Color.White)
                drawPath(arrow, Color.Black, style = Stroke(2f, join = StrokeJoin.Round))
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
    val wheel = minOf(40.dp, available * .24f)
    // Keep the pair centered at 72% of the image height, making room for the
    // wheel even when a portrait desktop is displayed on a landscape phone.
    val room = (available - wheel - margin * 2).coerceAtLeast(0.dp)
    val diameter = minOf(if (height <= 340.dp) 46.dp else 50.dp, height, room * .45f)
    val gap = minOf(width * .12f, 80.dp, room - diameter * 2)
    val group = diameter * 2 + gap
    val start = ((width - group) / 2).coerceIn(insets.start, insets.start + (room - group).coerceAtLeast(0.dp))
    val top = (height * .72f - diameter / 2).coerceIn(0.dp, height - diameter)
    return MouseKeyLayout(start, top, diameter, gap, insets.end + margin, wheel)
}

@Composable
internal fun MouseKeys(input: RemoteInput, collapsed: Boolean, windowWidth: Dp) {
    BoxWithConstraints(Modifier.fillMaxSize()) {
        val keys = mouseKeyLayout(maxWidth, maxHeight, railOverlap(windowWidth, collapsed))
        Row(Modifier.offset(keys.start, keys.top), horizontalArrangement = Arrangement.spacedBy(keys.gap)) {
            for (button in 1..2) {
                Box(Modifier.size(keys.diameter).background(Smoke, CircleShape).mouseButton(input, button),
                    contentAlignment = Alignment.Center) {
                    Canvas(Modifier.size(30.dp).graphicsLayer { scaleX = if (button == 1) 1f else -1f }) {
                        scale(size.width / 32f, pivot = Offset.Zero) {
                            val left = PathParser().parsePathString("M15 9Q15 7 13 7.5Q4 10 4 19V23Q4 25 6 25H13Q15 25 15 23Z")
                            val right = PathParser().parsePathString("M17 12Q17 10 19 11Q28 14 28 22V25Q28 27 26 27H19Q17 27 17 25Z")
                            drawPath(left.toPath(), Color.White)
                            drawPath(right.toPath(), Color.White.copy(alpha = .38f))
                            val marks = PathParser().parsePathString("M4 5L6 7M10 2L10.5 5M2 11L4 11.5")
                            drawPath(marks.toPath(), Color.White, style = Stroke(2f, cap = StrokeCap.Round))
                        }
                    }
                }
            }
        }
        Box(Modifier.align(Alignment.CenterEnd).padding(end = keys.wheelEnd).size(keys.wheelWidth, 78.dp)
            .background(Smoke, CircleShape).wheelInput(input), contentAlignment = Alignment.Center) {
            Wheel(Modifier.size(28.dp, 64.dp))
        }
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
