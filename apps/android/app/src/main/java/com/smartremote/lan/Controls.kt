package com.smartremote.lan

import androidx.compose.foundation.*
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.drawBehind
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.*
import androidx.compose.ui.semantics.*
import androidx.compose.ui.text.font.*
import androidx.compose.ui.text.style.*
import androidx.compose.ui.unit.*
import kotlin.math.roundToInt

private val shortcuts = ToolAction.entries.filter { it.keys.isNotEmpty() }

private fun runTool(tool: ToolAction, ui: SessionUi, input: RemoteInput) {
    if (!input.enabled) return
    when (tool) {
        ToolAction.Common -> {
            if (ui.commonOpen) input.clearOneShot()
            ui.commonOpen = !ui.commonOpen
        }
        ToolAction.Keyboard -> ui.edit(true)
        else -> {
            ui.commonOpen = false
            if (tool.keys.size == 1) input.keyTap(tool.keys.first()) else input.chord(tool.keys)
        }
    }
}

@Composable
internal fun Tool(modifier: Modifier, icon: Symbol, name: String, enabled: Boolean = true,
                  tint: Color = Silver, color: Color = Color.Transparent, action: () -> Unit) {
    val text = if (enabled) tint else Silver.copy(alpha = .48f)
    Column(modifier.clip(RoundedCornerShape(10.dp)).background(color)
        .clickable(enabled = enabled, onClick = action), verticalArrangement = Arrangement.Center,
        horizontalAlignment = Alignment.CenterHorizontally) {
        Glyph(icon, text, 18.dp)
        Spacer(Modifier.height(1.dp))
        Text(name, color = text, fontSize = 11.sp, lineHeight = 14.sp, maxLines = 1,
            fontWeight = FontWeight.Medium, overflow = TextOverflow.Ellipsis)
    }
}

internal val RailSize = 44.dp
internal val RailTabSize = 26.dp
internal val RailMargin = 6.dp

@Composable
internal fun BoxScope.LandscapeTools(ui: SessionUi, state: LanState, input: RemoteInput) {
    Box(Modifier.matchParentSize().displayCutoutPadding()) {
        if (ui.collapsed) {
            Box(Modifier.align(Alignment.CenterEnd).width(RailTabSize).height(50.dp)
                .clip(RoundedCornerShape(topStart = 12.dp, bottomStart = 12.dp))
                .background(Night.copy(alpha = .65f))
                .semantics { contentDescription = "展开工具栏" }
                .clickable { ui.collapse(false) }, contentAlignment = Alignment.Center) {
                Box(Modifier.graphicsLayer { scaleX = -1f }) { Glyph(Symbol.Arrow, Color.White, 16.dp) }
            }
        } else {
            Rail(Modifier.align(Alignment.CenterStart), ui, state, input, left = true)
            Rail(Modifier.align(Alignment.CenterEnd), ui, state, input, left = false)
        }
    }
}

@Composable
private fun Rail(modifier: Modifier, ui: SessionUi, state: LanState, input: RemoteInput, left: Boolean) {
    // Surface also absorbs taps between shortcuts, so they cannot hit the desktop.
    val actions = ui.tools.layout.side(left)
    val rows = if (state.viewOnly) (if (left) 5 else 6) else actions.size + if (left) 1 else 2
    Surface(modifier.padding(RailMargin).width(RailSize).height(48.dp * rows),
        color = Night.copy(alpha = .82f), shape = RoundedCornerShape(14.dp)) {
        Column(Modifier.padding(2.dp), horizontalAlignment = Alignment.CenterHorizontally) {
            RailItems(left, ui, state, input, actions)
        }
    }
}

@Composable
private fun ColumnScope.RailItems(left: Boolean, ui: SessionUi, state: LanState, input: RemoteInput, actions: List<ToolAction>) {
    val cell = Modifier.weight(1f).fillMaxWidth()
    if (left) {
        Tool(cell, Symbol.Signal, state.delayText.replace(" ", ""), tint = Green) { ui.show(Menu.Info) }
        if (state.viewOnly) {
            Tool(cell, Symbol.Eye, "仅观看") { ui.show(Menu.Guide) }
            Tool(cell, Symbol.Plus, "放大") { ui.surface.zoom(.25f) }
            Tool(cell, Symbol.Minus, "缩小") { ui.surface.zoom(-.25f) }
            Tool(cell, Symbol.Fit, "适应") { ui.surface.view = Viewport() }
        }
    } else {
        Tool(cell, Symbol.Settings, "设置", tint = Color.White, color = Blue) { ui.show(Menu.Settings) }
        if (state.viewOnly) {
            Tool(cell, Symbol.Keyboard, "键盘", false) {}
            Column(Modifier.weight(3f), horizontalAlignment = Alignment.CenterHorizontally,
                verticalArrangement = Arrangement.Center) {
                Glyph(Symbol.Eye, Silver)
                Text(state.grantText, fontSize = 11.sp, color = Silver)
            }
        }
    }
    if (!state.viewOnly) {
        for (action in actions) {
            val selected = action == ToolAction.Common && ui.commonOpen
            Tool(cell, action.icon, action.label, state.canOperate,
                tint = if (selected) Color.White else Silver,
                color = if (selected) Blue else Color.Transparent) { runTool(action, ui, input) }
        }
    }
    if (!left) Tool(cell, Symbol.Arrow, "收起") { ui.collapse(true) }
}

@Composable
internal fun PortraitHeader(ui: SessionUi, state: LanState) {
    Row(Modifier.fillMaxWidth().height(56.dp).padding(horizontal = 12.dp),
        verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(10.dp)) {
        Box(Modifier.size(36.dp).background(Tile, RoundedCornerShape(10.dp)), contentAlignment = Alignment.Center) {
            Glyph(Symbol.PC, Color.White, 18.dp)
        }
        Column(Modifier.weight(1f)) {
            Text(state.ip, fontWeight = FontWeight.Bold, fontSize = 16.sp, color = Color.White, maxLines = 1, overflow = TextOverflow.Ellipsis)
            val detail = if (state.viewOnly) state.grantText + " · " + state.route else state.route
            Text("●  $detail", color = if (state.viewOnly) Silver else Green,
                fontSize = 12.sp, maxLines = 1, overflow = TextOverflow.Ellipsis)
        }
        Row(Modifier.height(48.dp).clickable { ui.show(Menu.Info) },
            verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(5.dp)) {
            Glyph(Symbol.Signal, Green, 18.dp)
            Text(state.delayText, color = Green, fontSize = 13.sp, fontFamily = FontFamily.Monospace)
        }
        IconButton(onClick = { ui.show(Menu.Disconnect) }, modifier = Modifier.semantics { contentDescription = "断开远控" }
            .background(Color(0xFF30202A), RoundedCornerShape(14.dp))) { Glyph(Symbol.Power, Red) }
    }
}

@Composable
internal fun RowScope.Zoom(ui: SessionUi) {
    IconButton(onClick = { ui.surface.zoom(-.25f) }, modifier = Modifier.semantics { contentDescription = "缩小" }) {
        Glyph(Symbol.Minus, Silver)
    }
    TextButton(onClick = { ui.surface.view = Viewport() }) {
        Text((ui.surface.view.scale * 100).roundToInt().toString() + "%", fontFamily = FontFamily.Monospace, color = Silver)
    }
    IconButton(onClick = { ui.surface.zoom(.25f) }, modifier = Modifier.semantics { contentDescription = "放大" }) {
        Glyph(Symbol.Plus, Silver)
    }
    Spacer(Modifier.weight(1f))
    TextButton(onClick = ui::rotate) {
        Glyph(if (ui.wide) Symbol.Phone else Symbol.Fit, Silver, 18.dp)
        Text(if (ui.wide) "  竖屏" else "  横屏", color = Silver)
    }
}

@Composable
internal fun ColumnScope.PortraitTools(ui: SessionUi, state: LanState, input: RemoteInput) {
    Row(Modifier.fillMaxWidth().height(44.dp).padding(horizontal = 10.dp), verticalAlignment = Alignment.CenterVertically) {
        Zoom(ui)
    }
    Box(Modifier.weight(1f).fillMaxWidth().padding(horizontal = 14.dp)
        .clip(RoundedCornerShape(20.dp)).background(Color(0xFF1C2536)), contentAlignment = Alignment.Center) {
        when {
            state.viewOnly -> Column(horizontalAlignment = Alignment.CenterHorizontally) {
                Text(state.grantText, color = Silver)
                if (state.control) TextButton(onClick = { ui.model.pause(false) }) { Text("恢复控制") }
                else Text("双指缩放，拖动查看桌面", color = Silver, fontSize = 13.sp)
            }
            ui.shortcuts -> Column(Modifier.fillMaxSize().verticalScroll(rememberScrollState()).padding(8.dp)) {
                shortcuts.chunked(2).forEach { row ->
                    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        row.forEach { shortcut ->
                            OutlinedButton({ runTool(shortcut, ui, input) }, Modifier.weight(1f),
                                enabled = state.canOperate, shape = RoundedCornerShape(10.dp)) {
                                Glyph(shortcut.icon, Silver, 18.dp)
                                Text(" " + shortcut.label, color = Silver)
                            }
                        }
                    }
                }
            }
            ui.direct -> Column(Modifier.verticalScroll(rememberScrollState()).padding(14.dp),
                horizontalAlignment = Alignment.CenterHorizontally) {
                Text("轻点左击，长按松手右击", color = Silver, textAlign = TextAlign.Center)
                Text("滑动移动光标，按住再滑动拖拽", color = Silver, fontSize = 13.sp)
                Text("放大后单指滑动平移画面", color = Silver, fontSize = 13.sp)
                TextButton(onClick = { ui.direct = false }) { Text("切换到触控板") }
            }
            else -> TrackPad(input)
        }
    }
    Row(Modifier.fillMaxWidth().height(56.dp).padding(vertical = 4.dp, horizontal = 6.dp)) {
        val cell = Modifier.weight(1f).fillMaxHeight()
        Tool(cell, if (ui.direct) Symbol.Hand else Symbol.Touchpad, if (ui.direct) "直接触控" else "触控板",
            state.canOperate, color = if (!ui.shortcuts && !state.viewOnly) Tile else Color.Transparent) {
            if (ui.shortcuts) ui.shortcuts = false else ui.direct = !ui.direct
        }
        Tool(cell, Symbol.Keyboard, "键盘", state.canOperate) { ui.edit(true) }
        Tool(cell, Symbol.Command, "常用键", state.canOperate, color = if (ui.commonOpen) Blue else Color.Transparent) {
            runTool(ToolAction.Common, ui, input)
        }
        Tool(cell, Symbol.Swap, "快捷键", state.canOperate, color = if (ui.shortcuts) Tile else Color.Transparent) {
            ui.commonOpen = false
            input.clearOneShot()
            ui.shortcuts = !ui.shortcuts
        }
        Tool(cell, Symbol.Quality, "画质", state.display) { ui.show(Menu.Quality) }
        Tool(cell, Symbol.More, "更多") { ui.show(Menu.Settings) }
    }
}

@Composable
private fun TrackPad(input: RemoteInput) {
    Column(Modifier.fillMaxSize()) {
        BoxWithConstraints(Modifier.fillMaxWidth().weight(1f).drawBehind {
            val spacing = 16.dp.toPx().toInt().coerceAtLeast(1)
            for (x in spacing until size.width.toInt() step spacing) {
                for (y in spacing until size.height.toInt() step spacing)
                    drawCircle(Color(0xFF30425E), 1.dp.toPx(), Offset(x.toFloat(), y.toFloat()))
            }
        }.gestures(input, Mode.Pad), contentAlignment = Alignment.Center) {
            Column(horizontalAlignment = Alignment.CenterHorizontally) {
                if (this@BoxWithConstraints.maxHeight > 105.dp) Glyph(Symbol.Hand, Color(0xFF95B6FF), 40.dp)
                if (this@BoxWithConstraints.maxHeight > 65.dp) Text("滑动移动光标 · 长按后拖动", color = Silver, fontSize = 16.sp)
                if (this@BoxWithConstraints.maxHeight > 36.dp) Text("轻点左击 · 双指轻点右击 · 双指上下滚动", color = Silver, fontSize = 12.sp)
            }
        }
        Row(Modifier.fillMaxWidth().height(54.dp).background(Tile), verticalAlignment = Alignment.CenterVertically) {
            val key = Modifier.weight(1f).fillMaxHeight()
            Box(key.mouseButton(input, 1), contentAlignment = Alignment.Center) { Text("左键", color = Color.White) }
            Box(Modifier.width(66.dp).fillMaxHeight().background(Night.copy(alpha = .23f)).wheelInput(input),
                contentAlignment = Alignment.Center) { Glyph(Symbol.Mouse, Silver) }
            Box(key.mouseButton(input, 2), contentAlignment = Alignment.Center) { Text("右键", color = Color.White) }
        }
    }
}
