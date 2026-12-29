package com.smartremote.lan

import android.graphics.Rect
import android.os.Build
import android.view.ViewTreeObserver
import android.widget.Toast
import androidx.compose.foundation.*
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.layout.onSizeChanged
import androidx.compose.ui.platform.*
import androidx.compose.ui.semantics.*
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.*
import androidx.compose.ui.viewinterop.AndroidView

internal fun validLine(text: String): Boolean {
    if (text.length !in 1..1024) return false
    var lowExpected = false
    for (c in text) {
        if (c.isISOControl() || c == '\u2028' || c == '\u2029' || lowExpected != c.isLowSurrogate()) return false
        lowExpected = c.isHighSurrogate()
    }
    return !lowExpected
}

// Android 8–10 do not always dispatch IME insets with adjustNothing.
// The visible frame still excludes a docked keyboard on these devices.
@Composable
private fun legacyImeHeight(): Int {
    val root = LocalView.current.rootView
    var bottom by remember(root) { mutableIntStateOf(0) }
    val threshold = with(LocalDensity.current) { 80.dp.roundToPx() }
    DisposableEffect(root, threshold) {
        val frame = Rect()
        val listener = ViewTreeObserver.OnGlobalLayoutListener {
            root.getWindowVisibleDisplayFrame(frame)
            bottom = (root.height - frame.bottom).takeIf { it > threshold } ?: 0
        }
        root.viewTreeObserver.addOnGlobalLayoutListener(listener)
        onDispose { root.viewTreeObserver.removeOnGlobalLayoutListener(listener) }
    }
    return bottom
}

@Composable
private fun KeyboardButton(
    name: String, modifier: Modifier, active: Boolean = false, primary: Boolean = false,
    click: () -> Unit
) {
    val color = when {
        primary -> Blue
        active -> Color(0xFF354C79)
        else -> Tile
    }
    Box(modifier.fillMaxHeight().padding(horizontal = 2.dp, vertical = 3.dp)
        .clip(RoundedCornerShape(7.dp)).background(color)
        .semantics { if (active) selected = true }
        .clickable(onClick = click), contentAlignment = Alignment.Center) {
        Text(name, color = if (active || primary) Color.White else Silver, fontSize = 13.sp,
            maxLines = 1, softWrap = false)
    }
}

@Composable
private fun KeyboardActions(ui: SessionUi, input: RemoteInput, typing: PhoneTyping, editor: PhoneEditor?) {
    val computer = ui.computerKeyboard
    val context = LocalContext.current
    fun switch(toComputer: Boolean) {
        if (!toComputer && !ui.model.state.textInput) {
            Toast.makeText(context, "电脑端不支持文字直输，请升级电脑端或使用电脑键盘", Toast.LENGTH_SHORT).show()
            return
        }
        if (toComputer == computer) {
            if (!computer) editor?.show()
            return
        }
        ui.commonOpen = false
        input.clearModifiers()
        if (toComputer) editor?.hide()
        ui.computerKeyboard = toComputer
    }
    BoxWithConstraints(Modifier.fillMaxWidth().height(if (ui.wide) 42.dp else 46.dp)) {
        val roomy = maxWidth >= 500.dp
        val tiny = maxWidth < 330.dp
        Row(Modifier.fillMaxSize(), verticalAlignment = Alignment.CenterVertically) {
            if (typing.failed && !computer) {
                Text("文字未送达", color = Red, fontSize = 13.sp, modifier = Modifier.weight(1f))
                if (typing.retryable) KeyboardButton("重试", Modifier.width(58.dp), primary = true) { typing.retry() }
                KeyboardButton("清除", Modifier.width(58.dp)) { typing.discard() }
            } else {
                val tab = if (roomy) Modifier.width(90.dp) else Modifier.weight(if (tiny) .9f else 1.3f)
                KeyboardButton(if (tiny) "手机" else "手机键盘", tab, !computer) { switch(false) }
                KeyboardButton(if (tiny) "电脑" else "电脑键盘", tab, computer) { switch(true) }
                if (roomy) {
                    if (!computer) Text(typing.composing.ifEmpty { "● 直输" }, color = Green,
                        fontSize = 12.sp, maxLines = 1, overflow = TextOverflow.Ellipsis,
                        modifier = Modifier.weight(1f).padding(horizontal = 10.dp))
                    else Spacer(Modifier.weight(1f))
                }
                val action = if (roomy) Modifier.width(78.dp) else Modifier.weight(1f)
                KeyboardButton("常用键", action, ui.commonOpen) {
                    if (ui.commonOpen) input.clearOneShot()
                    ui.commonOpen = !ui.commonOpen
                }
                KeyboardButton(if (roomy) "⇧ ↵ 换行" else "换行", action) { input.chord(listOf(Shift, 13)) }
                if (!computer) KeyboardButton(if (roomy) "↵ 回车" else "回车", action, primary = true) {
                    input.keyTap(13)
                }
            }
            KeyboardButton("收起", Modifier.width(if (roomy) 54.dp else 40.dp)) {
                editor?.hide()
                ui.edit(false)
            }
        }
    }
}

@Composable
internal fun BoxScope.KeyboardBar(input: RemoteInput, ui: SessionUi, half: Dp, height: (Int) -> Unit) {
    val computer = ui.computerKeyboard
    val context = LocalContext.current
    val typing = remember(input) {
        PhoneTyping(input) { message -> Toast.makeText(context, message, Toast.LENGTH_SHORT).show() }
    }
    var editor by remember(input) { mutableStateOf<PhoneEditor?>(null) }
    val bottom = WindowInsets.ime.getBottom(LocalDensity.current)
    val legacy = if (Build.VERSION.SDK_INT < 30) legacyImeHeight() else 0
    val visible = maxOf(bottom, legacy) > 0
    var opened by remember(computer) { mutableStateOf(false) }
    LaunchedEffect(computer, visible) {
        if (!computer && visible) opened = true
        else if (!computer && opened) ui.edit(false)
    }
    DisposableEffect(input, computer) {
        if (!computer) input.beforeKey = typing::beforeKey
        onDispose { input.beforeKey = null }
    }
    DisposableEffect(Unit) {
        onDispose { (ui.activity as? MainActivity)?.restoreImmersiveMode() }
    }
    val lift = when {
        computer -> Modifier
        legacy > bottom -> Modifier.windowInsetsPadding(WindowInsets(bottom = legacy))
        else -> Modifier.imePadding()
    }
    Surface(Modifier.align(Alignment.BottomCenter).fillMaxWidth().onSizeChanged { height(it.height) }
        .then(lift), color = Panel) {
        Column(Modifier.navigationBarsPadding().displayCutoutPadding().padding(horizontal = 6.dp)) {
            Box {
                if (!computer) AndroidView(
                    factory = { ctx ->
                        PhoneEditor(ctx, typing) { input.enabled && ui.keyboard && !ui.computerKeyboard }
                            .also { editor = it }
                    },
                    modifier = Modifier.size(1.dp),
                    onRelease = { view ->
                        view.release()
                        if (editor === view) editor = null
                    }, update = {})
                KeyboardActions(ui, input, typing, editor)
            }
            if (computer) {
                val pad = if (ui.wide) minOf(half * 1.02f, 270.dp) else minOf(half, 335.dp)
                ComputerKeyboard(input, Modifier.fillMaxWidth().height(pad).padding(bottom = 5.dp))
            }
        }
    }
}
