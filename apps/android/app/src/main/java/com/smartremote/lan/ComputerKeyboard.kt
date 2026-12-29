package com.smartremote.lan

import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Text
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.semantics.*
import androidx.compose.ui.unit.*

// Each keycap describes a physical key on a US Windows keyboard. Shift is
// applied to the virtual key, not to a Unicode character on the phone.
private const val plain = "`1234567890-=[]\\;',./"
private const val shifted = "~!@#\$%^&*()_+{}|:\"<>?"
private val punctuation = listOf(0xC0) + "1234567890".map { it.code } +
    listOf(0xBD, 0xBB, 0xDB, 0xDD, 0xDC, 0xBA, 0xDE, 0xBC, 0xBE, 0xBF)

internal fun symbolKey(char: Char): List<Int> = when (char) {
    in 'a'..'z' -> listOf(char.uppercaseChar().code)
    in 'A'..'Z' -> listOf(Shift, char.code)
    ' ' -> listOf(32)
    in plain -> listOf(punctuation[plain.indexOf(char)])
    in shifted -> listOf(Shift, punctuation[shifted.indexOf(char)])
    else -> emptyList()
}

internal data class ComputerKey(val label: String, val vk: Int, val weight: Float = 1f,
                                val other: String? = null)

internal fun computerRows(narrow: Boolean): List<List<ComputerKey>> {
    fun keys(chars: String) = chars.map {
        val index = plain.indexOf(it)
        ComputerKey(it.uppercase(), symbolKey(it.lowercaseChar()).single(),
            other = shifted.getOrNull(index)?.toString())
    }
    val escape = ComputerKey("Esc", 27)
    val functions = (1..12).map { ComputerKey("F$it", 111 + it) }
    val edit = listOf(ComputerKey("Ins", 45), ComputerKey("Del", 46))
    val backspace = ComputerKey("⌫", 8, if (narrow) 1.5f else 1.9f)
    val tab = ComputerKey("Tab", 9, 1.55f)
    val caps = ComputerKey(if (narrow) "大写" else "Caps", 20, 1.7f)
    val enter = ComputerKey(if (narrow) "回车" else "↵ Enter", 13, if (narrow) 1.7f else 2.3f)
    val shift = ComputerKey(if (narrow) "⇧" else "Shift", Shift, if (narrow) 1.25f else 1.95f)
    val ctrl = ComputerKey("Ctrl", Ctrl, 1.45f)
    val alt = ComputerKey("Alt", Alt, 1.22f)
    val menu = ComputerKey("⋯", 93)
    val home = ComputerKey("Home", 36, 1.24f)
    val end = ComputerKey("End", 35, 1.24f)
    val pageUp = ComputerKey(if (narrow) "Pg↑" else "PgUp", 33, 1.24f)
    val pageDown = ComputerKey(if (narrow) "Pg↓" else "PgDn", 34, 1.24f)
    val up = ComputerKey("↑", 38)
    val bottom = listOf(ctrl, ComputerKey("Win", Win, 1.25f), alt,
        ComputerKey("空格", 32, if (narrow) 2.4f else 5.6f), alt) +
        (if (narrow) emptyList() else listOf(menu)) +
        listOf(ctrl, ComputerKey("←", 37), ComputerKey("↓", 40), ComputerKey("→", 39))
    return if (narrow) listOf(
        functions,
        listOf(escape) + edit + listOf(home, end, pageUp, pageDown, menu),
        keys("`1234567890") + backspace,
        listOf(tab) + keys("QWERTYUIOP"),
        listOf(caps) + keys("ASDFGHJKL") + enter,
        listOf(shift) + keys("ZXCVBNM,./") + shift,
        keys("-=[]\\;'") + up,
        bottom
    ) else listOf(
        listOf(escape) + functions + edit,
        keys("`1234567890-=") + backspace + home,
        listOf(tab) + keys("QWERTYUIOP[]\\") + end,
        listOf(caps) + keys("ASDFGHJKL;'") + listOf(enter, pageUp),
        listOf(shift) + keys("ZXCVBNM,./") + listOf(shift, up, pageDown),
        bottom
    )
}

@Composable
internal fun ComputerKeyboard(input: RemoteInput, modifier: Modifier) {
    BoxWithConstraints(modifier) {
        val narrow = maxWidth < 540.dp
        val rows = remember(narrow) { computerRows(narrow) }
        val small = maxWidth < 365.dp || maxHeight / rows.size < 27.dp
        val gap = if (small) 1.dp else 2.dp
        val useShift = input.active(Shift)
        Column(Modifier.fillMaxSize()) {
            rows.forEachIndexed { index, keys ->
                Row(Modifier.fillMaxWidth().weight(if (index == 0) .9f else 1f)) {
                    for (key in keys) {
                        val vk = key.vk
                        val graphic = vk in 0x30..0x39 || vk in 0x41..0x5A || vk >= 0xBA
                        val color = when {
                            vk == 13 || input.locked(vk) -> Blue
                            input.active(vk) -> Color(0xFF385EAE)
                            graphic -> Color(0xFF36455F)
                            else -> Tile
                        }
                        val label = if (key.other != null && useShift) key.other else key.label
                        val alternate = if (useShift) key.label else key.other
                        val shape = RoundedCornerShape(if (small) 4.dp else 6.dp)
                        val size = when {
                            graphic || vk in 37..40 || vk == 8 -> if (small) 12 else 15
                            small || narrow -> 10
                            else -> 12
                        }
                        Box(Modifier.weight(key.weight).fillMaxHeight().padding(gap)
                            .clip(shape).background(color)
                            .semantics {
                                when (vk) {
                                    8 -> contentDescription = "退格"
                                    13 -> contentDescription = "回车"
                                    93 -> contentDescription = "菜单"
                                }
                                if (input.active(vk)) stateDescription = if (input.locked(vk)) "锁定" else "单次"
                            }
                            .clickable { input.keyTap(vk) }, contentAlignment = Alignment.Center) {
                            if (key.other != null && alternate != null && !small) {
                                Text(alternate, Modifier.align(Alignment.TopStart).padding(start = 3.dp),
                                    color = Silver, fontSize = 9.sp, lineHeight = 10.sp, maxLines = 1)
                            }
                            Text(label, color = Color.White, fontSize = size.sp, lineHeight = (size+2).sp,
                                maxLines = 1, softWrap = false)
                        }
                    }
                }
            }
        }
    }
}
