package com.smartremote.lan

import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.tween
import androidx.compose.foundation.*
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.TransformOrigin
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.semantics.*
import androidx.compose.ui.unit.*

@Composable
internal fun BoxScope.CommonOverlay(ui: SessionUi, input: RemoteInput, keyboardHeight: Int) {
    if (!input.enabled || ui.menu != null) return
    val locks = modifierLabels.filterKeys { input.locked(it) }
    if (locks.isEmpty() && !ui.commonOpen) return

    // Only the drawer and release buttons receive touches. The remaining
    // desktop must still accept Ctrl-clicks, drags, and scroll gestures.
    val bottom = if (ui.keyboard) with(LocalDensity.current) { keyboardHeight.toDp() } else 0.dp
    BoxWithConstraints(Modifier.matchParentSize().displayCutoutPadding()
        .padding(bottom = bottom)) {
        if (ui.commonOpen) {
            val layout = ui.tools.layout
            val onRail = ui.wide && !ui.keyboard
            val left = onRail && ToolAction.Common in layout.side(true)
            val clearance = if (onRail) RailMargin + RailSize + 4.dp else 6.dp
            val available = (maxWidth - clearance * 2).coerceAtLeast(0.dp)
            val items = layout.favorites.size + 1
            val columns = minOf(items, ((available - 6.dp) / 46.dp).toInt().coerceAtLeast(1))
            val rowCount = (items + columns - 1) / columns
            val width = minOf(available, 54.dp * columns + 6.dp)
            val height = 46.dp * rowCount + 6.dp
            val y = if (onRail) {
                // Keep the drawer anchored to the customized slot rather than
                // assuming that the Common button is always on the left.
                val side = layout.side(left)
                val rows = side.size + if (left) 1 else 2
                val rail = minOf(48.dp * rows, maxHeight - RailMargin * 2)
                val slot = side.indexOf(ToolAction.Common) + 1
                (maxHeight - rail) / 2 + 2.dp + (rail - 4.dp) / rows * (slot + .5f) - height / 2
            } else maxHeight - height - if (ui.keyboard) 5.dp else 62.dp
            val minY = if (locks.isNotEmpty() && maxHeight >= height + 52.dp) 50.dp else 0.dp
            val top = y.coerceIn(minY, (maxHeight - height).coerceAtLeast(minY))
            val align = when {
                !onRail -> Alignment.TopCenter
                left -> Alignment.TopStart
                else -> Alignment.TopEnd
            }
            var opened by remember { mutableStateOf(false) }
            LaunchedEffect(Unit) { opened = true }
            val scale by animateFloatAsState(if (opened) 1f else .35f, tween(150), label = "常用键")
            Surface(Modifier.align(align).padding(horizontal = clearance).offset(y = top)
                .width(width).heightIn(max = (maxHeight - top).coerceAtLeast(0.dp))
                .graphicsLayer {
                    transformOrigin = TransformOrigin(if (left) 0f else if (onRail) 1f else .5f, .5f)
                    scaleX = scale
                    alpha = scale
                }, color = Color(0xF8152033), shape = RoundedCornerShape(14.dp), shadowElevation = 5.dp) {
                Column(Modifier.verticalScroll(rememberScrollState()).padding(5.dp),
                    verticalArrangement = Arrangement.spacedBy(4.dp)) {
                    for (row in (0 until items).chunked(columns)) {
                        Row(Modifier.fillMaxWidth().height(42.dp), horizontalArrangement = Arrangement.spacedBy(4.dp)) {
                            for (index in row) {
                                val key = layout.favorites.getOrNull(index)
                                val vk = key?.codes?.singleOrNull()
                                val active = vk != null && input.active(vk)
                                val locked = vk != null && input.locked(vk)
                                val tint = when {
                                    locked -> Blue
                                    active -> Color(0xFF37599C)
                                    key == null -> Night
                                    else -> Color(0xFF303E55)
                                }
                                Box(Modifier.weight(1f).fillMaxHeight().clip(RoundedCornerShape(9.dp))
                                    .background(tint).semantics {
                                        if (key == null) contentDescription = "常用键设置"
                                        if (active) stateDescription = if (locked) "锁定" else "单次"
                                    }.clickable {
                                        if (key == null) ui.show(Menu.CommonKeys)
                                        else {
                                            key.tap(input)
                                            if (vk == null || vk !in modifierLabels) ui.commonOpen = false
                                        }
                                    }, contentAlignment = Alignment.Center) {
                                    if (key == null) Glyph(Symbol.Settings, Silver, 17.dp)
                                    else Text(key.label, color = Color.White, fontSize = 13.sp,
                                        lineHeight = 16.sp, maxLines = 1, softWrap = false)
                                }
                            }
                        }
                    }
                }
            }
        }
        if (locks.isNotEmpty()) {
            Row(Modifier.align(Alignment.TopCenter).padding(top = 6.dp)
                .horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(5.dp)) {
                for ((vk, name) in locks) {
                    Row(Modifier.height(40.dp).clip(CircleShape).background(Blue)
                        .semantics { contentDescription = "解除 $name 锁定" }
                        .clickable { input.keyTap(vk) }.padding(horizontal = 10.dp),
                        verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(4.dp)) {
                        Canvas(Modifier.size(16.dp)) {
                            val u = size.width / 16
                            drawArc(Color.White, 180f, 180f, false, Offset(4.5f * u, 1.5f * u),
                                Size(7 * u, 10 * u), style = Stroke(1.6f * u))
                            drawRoundRect(Color.White, Offset(2.5f * u, 6.5f * u),
                                Size(11 * u, 8 * u), CornerRadius(2 * u))
                            drawCircle(Blue, u, Offset(8 * u, 10.5f * u))
                        }
                        Text(name, color = Color.White, fontSize = 13.sp)
                        Glyph(Symbol.Close, Color.White, 13.dp)
                    }
                }
            }
        }
    }
}
