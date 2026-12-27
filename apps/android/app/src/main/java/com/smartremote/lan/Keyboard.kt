package com.smartremote.lan

import android.graphics.Rect
import android.os.Build
import android.text.InputType
import android.view.KeyEvent
import android.view.View
import android.view.ViewTreeObserver
import android.view.inputmethod.BaseInputConnection
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputMethodManager
import android.widget.EditText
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
import androidx.compose.ui.unit.*
import androidx.compose.ui.viewinterop.AndroidView
import kotlinx.coroutines.delay

internal fun validLine(text: String): Boolean {
    if (text.length !in 1..1024) return false
    var lowExpected = false
    for (c in text) {
        if (c.isISOControl() || c == '\u2028' || c == '\u2029' || lowExpected != c.isLowSurrogate()) return false
        lowExpected = c.isHighSurrogate()
    }
    return !lowExpected
}

// A real local editor keeps selection, composition, suggestions and backspace
// on the phone. The Send action never also sends a Windows Enter key.
private fun EditText.submit(input: RemoteInput, ui: SessionUi) {
    if (!isAttachedToWindow || !hasWindowFocus() || !input.enabled || !ui.keyboard) return
    val line = text.toString()
    val warning = when {
        line.isEmpty() -> return
        !ui.model.state.textInput -> "请先升级电脑端，当前版本不支持整段文字输入"
        !validLine(line) -> "请发送单行文字，最多 1024 个字符，部分表情占多个字符"
        !input.commit(line) -> "暂时无法发送，文字已保留"
        else -> {
            BaseInputConnection.removeComposingSpans(text)
            text.clear()
            return
        }
    }
    Toast.makeText(context, warning, Toast.LENGTH_SHORT).show()
}

private fun EditText.insert(key: String) {
    var start = minOf(selectionStart, selectionEnd).coerceAtLeast(0)
    val end = maxOf(selectionStart, selectionEnd).coerceAtLeast(0)
    if (key == "退格" && start == end && start > 0) start = Character.offsetByCodePoints(text, start, -1)
    val replacement = when (key) {
        "退格" -> ""
        "空格" -> " "
        else -> key
    }
    text.replace(start, end, replacement)
    setSelection(start + replacement.length)
}

@Composable
private fun Key(label: String, modifier: Modifier, color: Color = Tile, click: () -> Unit) {
    Box(modifier.padding(2.dp).clip(RoundedCornerShape(6.dp))
        .background(color).clickable(onClick = click), contentAlignment = Alignment.Center) {
        Text(label, fontSize = 14.sp, color = Color.White, maxLines = 1)
    }
}

@Composable
private fun ColumnScope.CompactKeys(editor: EditText?) {
    var shifted by remember { mutableStateOf(false) }
    var symbols by remember { mutableStateOf(false) }
    val rows = if (symbols) listOf("1234567890", "!@#$%^&*()", "+-=_[]{}<>", ":;\"'/?\\|~")
        else listOf("1234567890", "qwertyuiop", "asdfghjkl", "zxcvbnm,.")
    rows.forEachIndexed { i, keys ->
        Row(Modifier.fillMaxWidth().weight(1f)) {
            val cell = Modifier.fillMaxHeight().weight(1f)
            if (i == 2) Key(if (symbols) "ABC" else "#+=", cell) { symbols = !symbols }
            if (i == 3) Key("⇧", cell, if (shifted) Blue else Tile) { shifted = !shifted }
            for (key in keys) {
                val label = if (shifted) key.uppercase() else key.toString()
                Key(label, cell) { editor?.insert(label) }
            }
            if (i == 1) Key("退格", Modifier.weight(1.5f).fillMaxHeight()) { editor?.insert("退格") }
            if (i == 3) Key("空格", Modifier.weight(2f).fillMaxHeight()) { editor?.insert("空格") }
        }
    }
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

internal fun useCompactKeyboard(wide: Boolean, preferSystem: Boolean?, ime: Int, half: Int): Boolean =
    wide && (preferSystem == false || (preferSystem == null && ime > half))

@Composable
internal fun BoxScope.KeyboardBar(input: RemoteInput, ui: SessionUi, half: Dp, height: (Int) -> Unit) {
    val context = LocalContext.current
    val preference = ui.preferences.landscapeSystem
    var system by remember { mutableStateOf(!ui.wide || preference != false) }
    var editor by remember { mutableStateOf<EditText?>(null) }
    var shortcuts by remember { mutableStateOf(false) }
    val density = LocalDensity.current
    val bottom = WindowInsets.ime.getBottom(density)
    val legacy = if (Build.VERSION.SDK_INT < 30) legacyImeHeight() else 0
    val imeHeight = maxOf(bottom, legacy)
    val halfPx = with(density) { half.roundToPx() }
    val visible = imeHeight > 0
    var opened by remember(system) { mutableStateOf(false) }
    LaunchedEffect(system, visible) {
        if (system && visible) opened = true
        else if (system && opened) ui.edit(false)
    }
    // Android owns the system IME window. Only our compact keyboard can be
    // capped directly. Respect an explicit switch back for Chinese and other IMEs.
    LaunchedEffect(system, preference, imeHeight, halfPx) {
        if (system && useCompactKeyboard(ui.wide, preference, imeHeight, halfPx)) {
            delay(160) // wait for the system keyboard animation to settle
            system = false
        }
    }
    LaunchedEffect(system, editor) {
        val field = editor ?: return@LaunchedEffect
        val manager = context.getSystemService(InputMethodManager::class.java)
        field.showSoftInputOnFocus = system
        field.requestFocus()
        if (system) field.post {
            if (field.isAttachedToWindow && field.isFocused && field.showSoftInputOnFocus)
                manager.showSoftInput(field, 0)
        } else manager.hideSoftInputFromWindow(field.windowToken, 0)
    }
    DisposableEffect(Unit) {
        onDispose { (ui.activity as? MainActivity)?.restoreImmersiveMode() }
    }
    val lift = when {
        !system -> Modifier.height(minOf(half, 226.dp))
        legacy > bottom -> Modifier.windowInsetsPadding(WindowInsets(bottom = legacy))
        else -> Modifier.imePadding()
    }
    Surface(Modifier.align(Alignment.BottomCenter).fillMaxWidth().onSizeChanged { height(it.height) }
        .then(lift), color = Panel) {
        Column(Modifier.navigationBarsPadding().displayCutoutPadding().padding(horizontal = 6.dp)) {
            Row(Modifier.fillMaxWidth().height(if (ui.wide) 38.dp else 46.dp),
                verticalAlignment = Alignment.CenterVertically) {
                val field = if (shortcuts) Modifier.width(1.dp) else Modifier.weight(1f)
                AndroidView(factory = {
                    EditText(it).apply {
                        isSaveEnabled = false
                        importantForAutofill = View.IMPORTANT_FOR_AUTOFILL_NO_EXCLUDE_DESCENDANTS
                        setSingleLine(true)
                        inputType = InputType.TYPE_CLASS_TEXT
                        imeOptions = EditorInfo.IME_ACTION_SEND or
                            EditorInfo.IME_FLAG_NO_PERSONALIZED_LEARNING or EditorInfo.IME_FLAG_NO_FULLSCREEN
                        showSoftInputOnFocus = system
                        setTextColor(android.graphics.Color.WHITE)
                        setHintTextColor(0xffb9c5db.toInt())
                        setPadding(12, 0, 12, 0)
                        textSize = 15f
                        background = null
                        hint = if (ui.model.state.textInput) "手机输入，回车发送" else "请升级电脑端以发送文字"
                        setOnEditorActionListener { _, action, event ->
                            when {
                                event != null -> {
                                    if (event.keyCode != KeyEvent.KEYCODE_ENTER &&
                                        event.keyCode != KeyEvent.KEYCODE_NUMPAD_ENTER) return@setOnEditorActionListener false
                                    if (event.action == KeyEvent.ACTION_DOWN && event.repeatCount == 0) submit(input, ui)
                                }
                                action == EditorInfo.IME_ACTION_SEND || action == EditorInfo.IME_ACTION_DONE ||
                                    action == EditorInfo.IME_ACTION_UNSPECIFIED -> submit(input, ui)
                                else -> return@setOnEditorActionListener false
                            }
                            true
                        }
                        editor = this
                    }
                }, modifier = field.fillMaxHeight().padding(vertical = 3.dp)
                    .background(Night, RoundedCornerShape(7.dp)), onRelease = { view ->
                    view.setOnEditorActionListener(null)
                    view.showSoftInputOnFocus = false
                    BaseInputConnection.removeComposingSpans(view.text)
                    view.context.getSystemService(InputMethodManager::class.java)
                        .hideSoftInputFromWindow(view.windowToken, 0)
                    view.clearFocus()
                    view.text.clear()
                    if (editor === view) editor = null
                }, update = {})
                val button = Modifier.width(50.dp).fillMaxHeight()
                if (shortcuts) {
                    Row(Modifier.weight(1f).horizontalScroll(rememberScrollState())) {
                        for ((name, vk) in listOf("退格" to 8, "回车" to 13, "Tab" to 9, "Esc" to 27,
                            "Del" to 46, "←" to 37, "↑" to 38, "↓" to 40, "→" to 39))
                            Key(name, button) { input.chord(listOf(vk)) }
                    }
                } else Key("发送", button, Blue) { editor?.submit(input, ui) }
                if (ui.wide) {
                    Key(if (system) "半屏键盘" else "手机输入法", Modifier.width(90.dp).fillMaxHeight()) {
                        system = !system
                        ui.preferences.landscapeSystem = system
                    }
                }
                Key(if (shortcuts) "文字" else "按键", button) { shortcuts = !shortcuts }
                Key("收起", button) { ui.edit(false) }
            }
            if (!system) CompactKeys(editor)
        }
    }
}
