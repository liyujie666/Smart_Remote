package com.smartremote.lan

import android.content.Context
import android.content.SharedPreferences
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue

// The enum name is the stored ID. Keep display labels and ordering independent.
internal enum class ToolAction(val label: String, val icon: Symbol, vararg codes: Int) {
    Save("保存", Symbol.Check, Ctrl, 83),
    NewLine("换行", Symbol.Esc, Shift, 13),
    Enter("回车", Symbol.Esc, 13),
    Copy("复制", Symbol.Copy, Ctrl, 67),
    Paste("粘贴", Symbol.Paste, Ctrl, 86),
    Undo("撤销", Symbol.Undo, Ctrl, 90),
    SelectAll("全选", Symbol.Hand, Ctrl, 65),
    Cut("剪切", Symbol.Edit, Ctrl, 88),
    Escape("Esc", Symbol.Esc, 27),
    Desktop("桌面", Symbol.PC, Win, 68),
    Switch("切换", Symbol.Swap, Alt, 9),
    Files("文件", Symbol.Folder, Win, 69),
    Keyboard("键盘", Symbol.Keyboard),
    Common("常用键", Symbol.Command),
    Close("关窗口", Symbol.Close, Alt, 115);

    val keys = codes.toList()
}

internal data class CommonKey(val label: String, val codes: List<Int>) {
    constructor(label: String, vk: Int) : this(label, listOf(vk))
    val id = codes.joinToString("+")
    fun tap(input: RemoteInput) {
        if (codes.size == 1) input.keyTap(codes.first()) else input.chord(codes)
    }
}

internal val modifierLabels = mapOf(Ctrl to "Ctrl", Alt to "Alt", Shift to "Shift", Win to "Win")
internal val commonKeyGroups = listOf(
    "常用" to modifierLabels.map { (vk, name) -> CommonKey(name, vk) } + listOf(
        CommonKey("Tab", 9), CommonKey("Esc", 27), CommonKey("回车", 13), CommonKey("空格", 32),
        CommonKey("退格", 8), CommonKey("Del", 46), CommonKey("Ins", 45), CommonKey("菜单", 93)),
    "导航" to listOf(
        CommonKey("←", 37), CommonKey("↑", 38), CommonKey("↓", 40), CommonKey("→", 39),
        CommonKey("Home", 36), CommonKey("End", 35), CommonKey("PgUp", 33), CommonKey("PgDn", 34),
        CommonKey("截屏", 44), CommonKey("暂停", 19), CommonKey("Caps", 20), CommonKey("Num", 144)),
    "功能键" to (1..12).map { CommonKey("F$it", it + 111) },
    "字母" to ('A'..'Z').map { CommonKey(it.toString(), it.code) },
    "数字符号" to "1234567890+-*/=.,;[]()_@#?!\\:'\"{}<>~|\u0060$%^&".map { CommonKey(it.toString(), symbolKey(it)) }
)
private val commonKeys = commonKeyGroups.flatMap { it.second }.associateBy { it.id }

internal const val RailSlots = 5
internal const val MaxCommon = 8

// Flat indices [0,5) and [5,10) keep empty slots addressable during editing.
internal data class ToolLayout(
    val rails: List<ToolAction?> = listOf(
        ToolAction.Common, ToolAction.Paste, ToolAction.Undo, ToolAction.Save, null,
        ToolAction.Keyboard, ToolAction.Copy, ToolAction.NewLine, ToolAction.Escape, null),
    val favorites: List<CommonKey> = listOf(9, 13, Ctrl, Shift).map { commonKeys.getValue(it.toString()) }
) {
    fun side(left: Boolean) = (if (left) rails.take(RailSlots) else rails.drop(RailSlots)).filterNotNull()
    fun compact(): ToolLayout = copy(rails = listOf(true, false).flatMap { left ->
        val actions = side(left)
        List(RailSlots) { actions.getOrNull(it) }
    })

    fun swap(from: Int, to: Int) = copy(rails = rails.toMutableList().apply {
        this[from] = rails[to]
        this[to] = rails[from]
    })

    fun assign(slot: Int, action: ToolAction?): ToolLayout {
        val used = if (action != null) rails.indexOf(action) else -1
        return if (used >= 0) swap(used, slot)
        else copy(rails = rails.toMutableList().apply { this[slot] = action })
    }

    fun moveKey(from: Int, to: Int) = copy(favorites = favorites.toMutableList().apply {
        val key = removeAt(from)
        add(to.coerceAtMost(size), key)
    })

    fun editKey(key: CommonKey, replace: Int = -1): ToolLayout {
        val used = favorites.indexOf(key)
        val items = favorites.toMutableList()
        when {
            replace in items.indices -> {
                if (used >= 0) items[used] = items[replace]
                items[replace] = key
            }
            used >= 0 && items.size > 1 -> items.removeAt(used)
            used < 0 && items.size < MaxCommon -> items.add(key)
        }
        return copy(favorites = items)
    }

    fun encode() = rails.joinToString(",") { it?.name ?: "-" } +
        "|" + favorites.joinToString(",") { it.id }

    companion object {
        fun decode(value: String?): ToolLayout {
            val parts = value?.split('|') ?: return ToolLayout()
            if (parts.size != 2) return ToolLayout()
            val actions = parts[0].split(',').map { name ->
                if (name == "-") null else ToolAction.entries.find { it.name == name } ?: return ToolLayout()
            }
            val keys = parts[1].split(',').map { commonKeys[it] ?: return ToolLayout() }
            if (actions.size != 2 * RailSlots || actions.filterNotNull().let { it.size != it.distinct().size } ||
                keys.size !in 1..MaxCommon || keys.distinct().size != keys.size) return ToolLayout()
            return ToolLayout(actions, keys)
        }
    }
}

internal class ToolPreferences(saved: String?, private val write: (String) -> Unit) {
    constructor(context: Context) : this(context.getSharedPreferences("remote-input", Context.MODE_PRIVATE))
    private constructor(prefs: SharedPreferences) : this(prefs.all["toolsV1"] as? String,
        { prefs.edit().putString("toolsV1", it).apply() })

    var layout by mutableStateOf(ToolLayout.decode(saved))
        private set

    fun applyLayout(draft: ToolLayout) {
        val next = draft.compact()
        if (next != layout) {
            layout = next
            write(next.encode())
        }
    }
}
