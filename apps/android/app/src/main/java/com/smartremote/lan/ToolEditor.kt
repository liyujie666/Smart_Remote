package com.smartremote.lan

import androidx.compose.foundation.*
import androidx.compose.foundation.gestures.detectDragGestures
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.*
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.layout.boundsInRoot
import androidx.compose.ui.layout.onGloballyPositioned
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.semantics.*
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.*
import kotlin.math.roundToInt

// Geometry is in root coordinates, so the same drag can cross columns and rows.
// Do not move composables under the finger until the drop is committed.
private class SlotDrag {
    val bounds = mutableMapOf<Int, Rect>()
    var pointer by mutableStateOf(Offset.Zero)
    var source by mutableIntStateOf(-1)
    var target by mutableIntStateOf(-1)
    fun reset() {
        source = -1
        target = -1
    }
}

private fun Modifier.slotBounds(drag: SlotDrag, index: Int): Modifier =
    onGloballyPositioned { drag.bounds[index] = it.boundsInRoot() }

@Composable
private fun Modifier.dragSlot(drag: SlotDrag, index: Int, onDrop: (Int, Int) -> Unit): Modifier {
    val update by rememberUpdatedState(onDrop)
    return pointerInput(drag, index) {
        detectDragGestures(
            onDragStart = {
                drag.source = index
                drag.pointer = (drag.bounds[index]?.topLeft ?: Offset.Zero) + it
            },
            onDragCancel = drag::reset,
            onDragEnd = {
                val to = drag.target
                drag.reset()
                if (to >= 0 && to != index) update(index, to)
            }
        ) { change, delta ->
            change.consume()
            drag.pointer += delta
            drag.target = drag.bounds.entries.firstOrNull { it.value.contains(drag.pointer) }?.key ?: -1
        }
    }
}

private val SelectionBlue = Color(0xFF25437A)
private val FocusBlue = Color(0xFF8FBAFF)
private val SlotShape = RoundedCornerShape(9.dp)

@Composable
private fun Chip(label: String, modifier: Modifier = Modifier, selected: Boolean = false,
                 tint: Color = if (selected) SelectionBlue else Tile, click: () -> Unit) {
    Box(modifier.clip(SlotShape).background(tint)
        .semantics { this.selected = selected }.clickable(onClick = click),
        contentAlignment = Alignment.Center) {
        Text(label, fontSize = 13.sp, lineHeight = 16.sp, maxLines = 1, softWrap = false,
            color = if (selected) Color.White else Silver, fontWeight = FontWeight.Medium)
    }
}

@Composable
internal fun ToolEditor(ui: SessionUi, page: Menu) {
    // Both tabs share one draft. Back/cancel never mutates the persisted settings.
    var draft by remember { mutableStateOf(ui.tools.layout) }
    var keys by remember { mutableStateOf(page == Menu.CommonKeys) }
    var slot by remember { mutableIntStateOf(draft.rails.indexOf(null).coerceAtLeast(0)) }
    var focus by remember { mutableIntStateOf(-1) }
    var group by remember { mutableIntStateOf(0) }
    var message by remember { mutableStateOf("") }
    val drag = remember(keys) { SlotDrag() }
    var origin by remember { mutableStateOf(Offset.Zero) }

    Surface(Modifier.fillMaxSize(), color = Color(0xFF131D2F)) {
        BoxWithConstraints(Modifier.fillMaxSize().safeDrawingPadding()
            .onGloballyPositioned { origin = it.boundsInRoot().topLeft }) {
            val narrow = maxWidth < 600.dp
            val small = maxWidth < 350.dp
            val padding = if (narrow) 10.dp else 18.dp
            val gap = if (narrow) 6.dp else 8.dp
            val cell = ((maxHeight - 128.dp - gap * 4) / 5).coerceIn(38.dp, 54.dp)
            Column(Modifier.fillMaxSize().padding(horizontal = padding)) {
                Row(Modifier.fillMaxWidth().height(54.dp),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(5.dp)) {
                    Box(Modifier.size(34.dp).clip(CircleShape)
                        .semantics { contentDescription = "取消修改" }.clickable { ui.show(null) },
                        contentAlignment = Alignment.Center) {
                        Glyph(Symbol.Close, Silver, 18.dp)
                    }
                    Row(Modifier.weight(1f).widthIn(max = 210.dp).background(Night, RoundedCornerShape(12.dp))
                        .padding(3.dp), horizontalArrangement = Arrangement.spacedBy(2.dp)) {
                        for (tab in listOf(false, true)) {
                            val selected = tab == keys
                            Chip(if (tab) "常用键" else "工具栏", Modifier.weight(1f).height(34.dp),
                                selected, if (selected) Tile else Night) {
                                keys = tab
                                message = ""
                                focus = -1
                            }
                        }
                    }
                    Chip(if (small) "默认" else "恢复默认", Modifier.width(if (small) 44.dp else 70.dp)
                        .height(38.dp), tint = Color.Transparent) {
                        val defaults = ToolLayout()
                        draft = if (keys) draft.copy(favorites = defaults.favorites) else draft.copy(rails = defaults.rails)
                        slot = draft.rails.indexOf(null).coerceAtLeast(0)
                        focus = -1
                        group = 0
                        message = "已恢复默认，点完成保存"
                    }
                    Chip("完成", Modifier.width(if (narrow) 50.dp else 72.dp).height(36.dp), true, Blue) {
                        ui.tools.applyLayout(draft)
                        ui.show(null)
                        if (keys && ui.model.state.canOperate && (!ui.wide ||
                                (!ui.collapsed && ToolAction.Common in draft.rails))) ui.commonOpen = true
                    }
                }
                val helper = when {
                    message.isNotEmpty() -> message
                    keys && focus >= 0 -> "选下方按键替换，或点另一位置移动"
                    keys -> "点按添加或移除，拖动上方按键排序"
                    else -> "点选位置后添加或替换，拖动换位"
                }
                Text(helper, color = if (message.isEmpty()) Silver else FocusBlue,
                    fontSize = 12.sp, lineHeight = 17.sp, modifier = Modifier.padding(vertical = 3.dp))
                key(keys) {
                    Column(Modifier.weight(1f).fillMaxWidth().verticalScroll(rememberScrollState())
                        .padding(top = 5.dp, bottom = 12.dp)) {
                        if (keys) {
                            KeyEditor(draft, narrow, drag, focus, group,
                                selectGroup = { group = it },
                                selectSlot = { index ->
                                    if (focus >= 0 && focus != index) {
                                        draft = draft.moveKey(focus, index)
                                        focus = -1
                                    } else focus = if (index == focus) -1 else index
                                    message = ""
                                },
                                move = { from, to ->
                                    draft = draft.moveKey(from, to)
                                    focus = -1
                                    message = ""
                                },
                                edit = { key, remove ->
                                    val replace = if (remove) -1 else focus
                                    message = when {
                                        replace < 0 && key in draft.favorites && draft.favorites.size == 1 -> "请至少保留一个按键"
                                        replace < 0 && key !in draft.favorites && draft.favorites.size == MaxCommon -> "已放满 8 个键，选上方按键可替换"
                                        else -> ""
                                    }
                                    draft = draft.editKey(key, replace)
                                    focus = -1
                                })
                        } else {
                            val select: (Int) -> Unit = { slot = it; message = "" }
                            val panels: @Composable (Modifier, Modifier) -> Unit = { sideModifier, actionsModifier ->
                                RailEditor(sideModifier, draft, drag, slot, cell, gap, select,
                                    remove = { draft = draft.assign(it, null); select(it) },
                                    swap = { from, to -> draft = draft.swap(from, to); select(to) })
                                ActionLibrary(actionsModifier, draft, slot, cell, gap) { action ->
                                    draft = draft.assign(slot, action)
                                    val start = if (slot < RailSlots) 0 else RailSlots
                                    val empty = (start until start + RailSlots).firstOrNull { draft.rails[it] == null }
                                    select(empty ?: slot)
                                }
                            }
                            if (narrow) {
                                Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
                                    panels(Modifier.fillMaxWidth(), Modifier.fillMaxWidth())
                                }
                            } else {
                                Row(horizontalArrangement = Arrangement.spacedBy(18.dp)) {
                                    panels(Modifier.weight(1f), Modifier.weight(1f))
                                }
                            }
                        }
                    }
                }
            }
            if (drag.source >= 0) {
                val label = if (keys) draft.favorites.getOrNull(drag.source)?.label else draft.rails.getOrNull(drag.source)?.label
                if (label != null) {
                    val offset = drag.pointer - origin
                    val preview = with(LocalDensity.current) {
                        IntOffset(offset.x.roundToInt() - 36.dp.roundToPx(), offset.y.roundToInt() - 26.dp.roundToPx())
                    }
                    Box(Modifier.offset { preview }.size(72.dp, 44.dp).background(Blue, SlotShape),
                        contentAlignment = Alignment.Center) { Text(label, color = Color.White, fontSize = 14.sp) }
                }
            }
        }
    }
}

@Composable
private fun RailEditor(modifier: Modifier, draft: ToolLayout, drag: SlotDrag, slot: Int, cell: Dp, gap: Dp,
                       select: (Int) -> Unit, remove: (Int) -> Unit, swap: (Int, Int) -> Unit) {
    Row(modifier, horizontalArrangement = Arrangement.spacedBy(gap)) {
        for (side in 0..1) {
            Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(gap)) {
                Text(if (side == 0) "左侧" else "右侧", fontSize = 14.sp, lineHeight = 18.sp, color = Color.White)
                for (i in 0 until RailSlots) {
                    val index = side * RailSlots + i
                    val tool = draft.rails[index]
                    val active = drag.target == index || (drag.source == -1 && slot == index)
                    val outline = when {
                        drag.target == index -> Green
                        active -> FocusBlue
                        else -> Color.Transparent
                    }
                    Row(Modifier.fillMaxWidth().height(cell).slotBounds(drag, index)
                        .border(1.dp, outline, SlotShape).clip(SlotShape)
                        .background(if (active) SelectionBlue else Tile), verticalAlignment = Alignment.CenterVertically) {
                        if (tool == null) {
                            Chip("＋ 添加", Modifier.fillMaxSize(), active, Color.Transparent) { select(index) }
                        } else {
                            Row(Modifier.weight(1f).fillMaxHeight().dragSlot(drag, index, swap)
                                .clickable { select(index) }.padding(start = 7.dp),
                                verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(5.dp)) {
                                Text("⠿", color = Silver, fontSize = 12.sp)
                                Glyph(tool.icon, Color.White, 15.dp)
                                Text(tool.label, color = Color.White, maxLines = 1, overflow = TextOverflow.Ellipsis, fontSize = 13.sp)
                            }
                            Box(Modifier.width(33.dp).fillMaxHeight().semantics { contentDescription = "移除" + tool.label }
                                .clickable { remove(index) }, contentAlignment = Alignment.Center) {
                                Glyph(Symbol.Minus, Silver, 18.dp)
                            }
                        }
                    }
                }
            }
        }
    }
}

@Composable
private fun ActionLibrary(modifier: Modifier, draft: ToolLayout, slot: Int, cell: Dp, gap: Dp, pick: (ToolAction) -> Unit) {
    Column(modifier, verticalArrangement = Arrangement.spacedBy(gap)) {
        val label = (if (draft.rails[slot] == null) "添加到" else "替换") +
            (if (slot < RailSlots) "左侧" else "右侧") + " · " + (slot % RailSlots + 1)
        Row(verticalAlignment = Alignment.CenterVertically) {
            Text("可选操作   ", fontSize = 14.sp, lineHeight = 18.sp, color = Color.White)
            Text(label, fontSize = 12.sp, lineHeight = 18.sp, color = FocusBlue)
        }
        ToolAction.entries.chunked(3).forEach { row ->
            Row(Modifier.fillMaxWidth().height(cell), horizontalArrangement = Arrangement.spacedBy(gap)) {
                row.forEach { action ->
                    val active = draft.rails[slot] == action
                    val used = action in draft.rails
                    val tint = if (used && !active) Silver else Color.White
                    Box(Modifier.weight(1f).fillMaxHeight().clip(SlotShape)
                        .background(if (active) SelectionBlue else Tile).clickable { pick(action) },
                        contentAlignment = Alignment.Center) {
                        Row(horizontalArrangement = Arrangement.spacedBy(4.dp), verticalAlignment = Alignment.CenterVertically) {
                            Glyph(action.icon, tint, 15.dp)
                            Text(action.label, color = tint, fontSize = 13.sp, maxLines = 1)
                        }
                        if (used) Box(Modifier.align(Alignment.TopEnd).padding(3.dp)) {
                            Glyph(Symbol.Check, FocusBlue, 11.dp)
                        }
                    }
                }
            }
        }
    }
}

@Composable
private fun KeyEditor(draft: ToolLayout, narrow: Boolean, drag: SlotDrag, focus: Int, group: Int,
                      selectGroup: (Int) -> Unit, selectSlot: (Int) -> Unit, move: (Int, Int) -> Unit,
                      edit: (CommonKey, Boolean) -> Unit) {
    val columns = if (narrow) 4 else 8
    Text("抽屉按键    " + draft.favorites.size + " / $MaxCommon", color = Color.White,
        fontSize = 14.sp, lineHeight = 18.sp, fontWeight = FontWeight.Medium)
    for (row in (0 until MaxCommon).chunked(columns)) {
        Row(Modifier.fillMaxWidth().padding(top = 8.dp).height(46.dp),
            horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            for (index in row) {
                val item = draft.favorites.getOrNull(index)
                val border = if (drag.target == index) Green else if (focus == index) FocusBlue else Tile
                Box(Modifier.weight(1f).fillMaxHeight().slotBounds(drag, index)
                    .clip(SlotShape).background(if (focus == index) SelectionBlue else if (item == null) Night else Tile)
                    .border(1.dp, border, SlotShape), contentAlignment = Alignment.Center) {
                    if (item == null) Glyph(Symbol.Plus, Silver.copy(alpha = .45f), 15.dp)
                    else {
                        Box(Modifier.fillMaxSize().dragSlot(drag, index, move).clickable { selectSlot(index) },
                            contentAlignment = Alignment.Center) {
                            Text(item.label, color = Color.White, fontSize = 13.sp, maxLines = 1)
                        }
                        Box(Modifier.align(Alignment.TopEnd).size(21.dp).clip(CircleShape)
                            .background(Color(0xFF425677)).semantics { contentDescription = "移除 " + item.label }
                            .clickable { edit(item, true) }, contentAlignment = Alignment.Center) {
                            Glyph(Symbol.Close, Color.White, 13.dp)
                        }
                    }
                }
            }
        }
    }
    Row(Modifier.fillMaxWidth().padding(vertical = 10.dp).horizontalScroll(rememberScrollState()),
        horizontalArrangement = Arrangement.spacedBy(5.dp)) {
        commonKeyGroups.forEachIndexed { index, (label, _) ->
            Chip(label, Modifier.height(34.dp).width(if (label.length <= 2) 54.dp else if (label.length == 3) 62.dp else 74.dp),
                group == index, if (group == index) SelectionBlue else Color.Transparent) { selectGroup(index) }
        }
    }
    val options = commonKeyGroups[group].second
    val count = if (narrow) (if (options.size <= 12) 4 else 6) else if (options.size <= 12) 6 else 10
    for (row in options.chunked(count)) {
        Row(Modifier.fillMaxWidth().height(if (narrow || options.size > 12) 40.dp else 47.dp),
            horizontalArrangement = Arrangement.spacedBy(6.dp)) {
            for (key in row) {
                val selected = key in draft.favorites
                Box(Modifier.weight(1f).fillMaxHeight().padding(bottom = 5.dp)) {
                    Chip(key.label, Modifier.fillMaxSize(), selected) { edit(key, false) }
                    if (selected) Box(Modifier.align(Alignment.TopEnd).padding(3.dp)) { Glyph(Symbol.Check, FocusBlue, 10.dp) }
                }
            }
            repeat(count - row.size) { Spacer(Modifier.weight(1f)) }
        }
    }
}
