package com.smartremote.lan

import androidx.compose.animation.*
import androidx.compose.animation.core.tween
import androidx.compose.foundation.*
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.selection.toggleable
import androidx.compose.foundation.shape.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.scale
import androidx.compose.ui.graphics.*
import androidx.compose.ui.semantics.*
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.*

@Composable
internal fun BoxWithConstraintsScope.SessionPanel(ui: SessionUi, state: LanState) {
    val page = ui.menu ?: return
    if (page == Menu.PointerLayout) {
        Button(onClick = { ui.show(null) }, Modifier.align(Alignment.TopCenter).safeDrawingPadding(),
            colors = ButtonDefaults.buttonColors(containerColor = Blue, contentColor = Color.White)) {
            Text("拖动按键调整位置 · 完成")
        }
        return
    }
    if (page == Menu.Toolbar || page == Menu.CommonKeys) {
        ToolEditor(ui, page)
        return
    }
    if (page == Menu.Disconnect) {
        AlertDialog(onDismissRequest = { ui.show(null) }, title = { Text("断开连接？") },
            text = { Text("将结束与 " + state.ip + " 的远程会话。") },
            confirmButton = {
                TextButton(onClick = { ui.model.disconnect() }) { Text("断开连接", color = Red) }
            }, dismissButton = {
                TextButton(onClick = { ui.show(null) }) { Text("继续会话") }
            })
        return
    }
    val shape = if (ui.wide) RoundedCornerShape(topStart = 16.dp, bottomStart = 16.dp)
        else RoundedCornerShape(topStart = 20.dp, topEnd = 20.dp)
    val panel = if (ui.wide) Modifier.align(Alignment.CenterEnd).displayCutoutPadding()
        .width(minOf(maxWidth * .88f, 312.dp)).fillMaxHeight()
        else Modifier.align(Alignment.BottomCenter).widthIn(max = 440.dp).fillMaxWidth().heightIn(max = maxHeight * .94f)
    val title = when (page) {
        Menu.Settings -> "远控设置"
        Menu.More -> "更多"
        Menu.Quality -> "画质配置"
        Menu.Info -> "连接信息"
        Menu.Guide -> "手势指南"
        else -> return
    }
    var visible by remember { mutableStateOf(false) }
    LaunchedEffect(Unit) { visible = true }
    Box(Modifier.matchParentSize().background(Color.Black.copy(alpha = .38f))
        .clickable(onClickLabel = "关闭面板") { ui.show(null) })
    val enter = if (ui.wide) slideInHorizontally(tween(220)) { it } else slideInVertically(tween(220)) { it }
    AnimatedVisibility(visible, panel, enter = enter) {
        Surface(Modifier.fillMaxWidth(), color = Panel, shape = shape) {
            Column(Modifier.padding(horizontal = 12.dp, vertical = 4.dp)) {
                Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
                    Text(title, Modifier.weight(1f), fontSize = 17.sp, color = Color.White, fontWeight = FontWeight.Bold)
                    IconButton(onClick = { ui.show(null) }, modifier = Modifier.size(40.dp).semantics { contentDescription = "关闭面板" }) {
                        Glyph(Symbol.Close, Silver, 18.dp)
                    }
                }
                key(page) {
                    Column(Modifier.verticalScroll(rememberScrollState()).padding(bottom = 6.dp),
                        verticalArrangement = Arrangement.spacedBy(if (page == Menu.Settings) 5.dp else 8.dp)) {
                        when (page) {
                            Menu.Settings -> Settings(ui, state)
                            Menu.More -> {
                                Row(verticalAlignment = Alignment.CenterVertically) { Zoom(ui) }
                                if (ui.preferences.landscape != null) {
                                    Line(Symbol.Phone, "恢复跟随系统方向") { ui.setOrientation(null) }
                                }
                                Line(Symbol.Hand, "手势指南") { ui.show(Menu.Guide) }
                                Line(Symbol.Signal, "连接信息", state.delayText) { ui.show(Menu.Info) }
                            }
                            Menu.Quality -> {
                                Text("视频分辨率上限", color = Silver)
                                Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                                    for ((label, size) in listOf("720p" to 720, "1080p" to 1080, "2K" to 1440)) {
                                        val chosen = state.limit == size
                                        Surface(onClick = { ui.model.limit(size) }, Modifier.weight(1f),
                                            enabled = state.display, color = if (chosen) Blue else Tile, shape = RoundedCornerShape(10.dp)) {
                                            Box(Modifier.height(40.dp), contentAlignment = Alignment.Center) {
                                                Text(label, color = Color.White, fontSize = 14.sp)
                                            }
                                        }
                                    }
                                }
                                Text("仅限制传输画面的尺寸，电脑的显示设置保持不变。", color = Silver, fontSize = 13.sp)
                            }
                            Menu.Info -> {
                                Detail("连接方式", state.route)
                                Detail("电脑", state.ip)
                                Detail("当前权限", if (state.viewOnly) state.grantText else "允许控制")
                                Detail("往返延迟", state.delayText)
                                Detail("实际画面", if (state.width == 0) "等待首帧" else state.width.toString() + " × " + state.height)
                                Detail("分辨率上限", state.quality)
                                Detail("电脑声音", state.audioStatus)
                            }
                            Menu.Guide -> {
                                Text("双指捏合缩放画面。放大后，鼠标指针模式下双指左右平移，其他模式下单指平移。", color = Silver)
                                if (state.control) {
                                    Text("屏幕触控时轻点左击，长按松手右击。滑动移动光标，放大后滑动平移画面。要拖拽选中，先按住目标不动再滑动。", color = Silver)
                                    Text("拖动虚拟鼠标只移动光标，轻点左右键才点击。", color = Silver)
                                    Text("使用触控板或鼠标指针时，滑动移动光标，轻点左击，双指轻点右击，双指上下滑动滚动页面。触控板上长按后滑动可拖拽。", color = Silver)
                                    Text("横屏鼠标指针下，先对准起点，在画面上稍按再滑动，或轻点后立即在原处滑动，即可拖选。也可以按住左键直接拖动，或按住左键用另一根手指滑动画面。松开左键结束拖选。", color = Silver)
                                    Text("滚轮拖得越远越快，回中或松手即停。在「设置 → 调整按键位置」中可移动三个按键。右键和滚轮也能长按后移位。", color = Silver)
                                    Text("手机键盘点候选词或用空格选词后，文字会直接输入到电脑。回车单独触发，换行使用 Shift + 回车。切换电脑键盘可使用功能键、方向键和组合键。", color = Silver)
                                    Text("常用键中单击 Ctrl、Alt、Shift 或 Win 可作用一次，双击锁定。锁定 Ctrl 后连续点击文件可多选，点击蓝色锁定标识可解锁。设置中可更换按键或调整两侧工具栏。", color = Silver)
                                    Text("打开键盘后滑动画面移动鼠标，轻点左击。横屏画面会跟随光标上下移动。", color = Silver)
                                }
                            }
                            else -> Unit
                        }
                        if (page != Menu.Settings) {
                            Button(onClick = { ui.show(Menu.Settings) }, Modifier.fillMaxWidth(),
                                colors = ButtonDefaults.buttonColors(containerColor = Blue, contentColor = Color.White)) { Text("完成") }
                        }
                    }
                }
            }
        }
    }
}

@Composable
private fun Settings(ui: SessionUi, state: LanState) {
    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
        val cell = Modifier.weight(1f).height(50.dp)
        Tool(cell, Symbol.Power, "断开远控", tint = Red, color = Color(0xFF452B35)) { ui.show(Menu.Disconnect) }
        Tool(cell, if (ui.wide) Symbol.Phone else Symbol.Fit, if (ui.wide) "竖屏" else "横屏",
            color = Tile, action = ui::rotate)
        Tool(cell, Symbol.Eye, when {
            !state.control -> "只读授权"
            state.paused -> "恢复控制"
            else -> "仅观看"
        }, state.control, color = if (state.paused) Blue else Tile, tint = Color.White) {
            ui.model.pause(!state.paused)
            ui.show(null)
        }
    }
    if (!state.viewOnly) {
        Row(Modifier.fillMaxWidth().background(Night, RoundedCornerShape(10.dp)).padding(3.dp)) {
            for (direct in listOf(true, false)) {
                val selected = ui.direct == direct
                Surface(onClick = {
                    ui.direct = direct
                    ui.shortcuts = false
                }, Modifier.weight(1f).height(34.dp), shape = RoundedCornerShape(8.dp),
                    color = if (selected) Blue else Night) {
                    Row(verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.Center) {
                        Glyph(if (direct) Symbol.Hand else Symbol.Cursor, Color.White, 16.dp)
                        Text(if (direct) " 屏幕触控" else if (ui.wide) " 鼠标指针" else " 触控板",
                            color = Color.White, fontSize = 13.sp)
                    }
                }
            }
        }
        if (ui.wide) {
            SettingSwitch(Symbol.Mouse, if (ui.direct) "虚拟鼠标" else "鼠标按键",
                checked = if (ui.direct) ui.floating else ui.buttons) {
                if (ui.direct) ui.floating = it else ui.buttons = it
            }
            if (!ui.direct && ui.buttons) {
                Line(Symbol.Swap, "调整按键位置") { ui.show(Menu.PointerLayout) }
            }
        }
        Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
            Line(Symbol.Swap, "工具栏", modifier = Modifier.weight(1f)) { ui.show(Menu.Toolbar) }
            Line(Symbol.Command, "常用键", modifier = Modifier.weight(1f)) { ui.show(Menu.CommonKeys) }
        }
    }
    SettingSwitch(Symbol.Speaker, "电脑声音", state.audio && !state.muted,
        state.audioStatus, enabled = state.audio) { ui.model.mute(!it) }
    if (!state.audio && !state.audioStopped) {
        Text(if (state.accountCall) "需要声音时，请用「远程协助」连接，在电脑确认时勾选共享系统声音。"
            else "请在电脑确认连接时勾选共享系统声音。", color = Silver, fontSize = 12.sp, lineHeight = 17.sp,
            modifier = Modifier.padding(horizontal = 6.dp))
    }
    if (ui.wide) {
        SettingSwitch(Symbol.Fit, "保持原比例", ui.fit, if (ui.fit) "完整显示" else "铺满屏幕") {
            ui.fit = it
            ui.surface.view = Viewport()
        }
    }
    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
        if (state.display) Line(Symbol.Quality, "画质", state.quality, Modifier.weight(1f)) { ui.show(Menu.Quality) }
        Line(Symbol.More, "更多", modifier = Modifier.weight(1f)) { ui.show(Menu.More) }
    }
}

private val LanState.audioStatus get() = when {
    audioStopped -> "电脑已停止共享"
    !audio -> "电脑未授权"
    audioError -> "播放失败，可重试"
    muted -> "已静音"
    else -> "已开启"
}

@Composable
private fun SettingSwitch(icon: Symbol, label: String, checked: Boolean, summary: String = "",
                          enabled: Boolean = true, onChange: (Boolean) -> Unit) {
    Row(Modifier.fillMaxWidth().heightIn(min = 38.dp)
        .toggleable(checked, enabled = enabled, role = Role.Switch, onValueChange = onChange)
        .padding(start = 6.dp), verticalAlignment = Alignment.CenterVertically) {
        Glyph(icon, Silver, 17.dp)
        Text("  $label", Modifier.weight(1f), color = Color.White, fontSize = 13.sp)
        Text(summary, fontSize = 12.sp, color = Silver)
        Switch(checked, onCheckedChange = null, modifier = Modifier.scale(.75f), enabled = enabled)
    }
}

@Composable
private fun Detail(name: String, value: String) {
    Row(Modifier.fillMaxWidth()) {
        Text(name, color = Silver, fontSize = 14.sp)
        Text(value, Modifier.weight(1f).padding(start = 12.dp), color = Color.White, fontSize = 14.sp, textAlign = TextAlign.End)
    }
}

@Composable
private fun Line(icon: Symbol, label: String, summary: String = "", modifier: Modifier = Modifier, click: () -> Unit) {
    Surface(onClick = click, modifier = modifier.height(40.dp), shape = RoundedCornerShape(10.dp), color = Tile) {
        Row(Modifier.fillMaxWidth().padding(horizontal = 10.dp),
            verticalAlignment = Alignment.CenterVertically) {
            Glyph(icon, Silver, 17.dp)
            Text("  " + label, Modifier.weight(1f), color = Color.White, fontSize = 13.sp)
            Text(summary + "  ›", fontSize = 12.sp, color = Silver)
        }
    }
}
