package com.smartremote.lan

import android.content.Context
import android.os.Build
import android.text.InputType
import android.text.Selection
import android.view.KeyEvent
import android.view.View
import android.view.inputmethod.BaseInputConnection
import android.view.inputmethod.CompletionInfo
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputConnection
import android.view.inputmethod.InputMethodManager
import android.view.inputmethod.TextAttribute
import androidx.annotation.RequiresApi
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue

// Only uncommitted text belongs on the phone. Never diff a local copy of the
// desktop field: it may have changed since the last click or video frame.
internal class PhoneTyping(
    private val input: RemoteInput,
    private val warn: (String) -> Unit
) {
    var composing by mutableStateOf("")
        private set
    private var pending: String? by mutableStateOf(null)
    private var finishing = false
    val failed get() = pending != null

    fun stage(text: String) {
        finishing = false
        composing = text
    }

    fun beforeKey(vk: Int): Boolean {
        if (vk != 13) return true
        return when {
            failed -> { warn("上次输入未送达，请先重试或清除"); false }
            composing.isNotEmpty() -> { warn("请先在手机上确认选词"); false }
            else -> true
        }
    }

    fun enter(shift: Boolean = false) {
        if (finishing) finish()
        if (!input.enabled || !beforeKey(13)) return
        if (shift) input.chord(listOf(Shift, 13)) else input.keyTap(13)
    }

    fun requestFinish() {
        finishing = composing.isNotEmpty()
    }

    fun finish() {
        finishing = false
        if (composing.isNotEmpty()) commit(composing)
    }

    fun commit(text: String) {
        if (!input.enabled) return
        // A word followed by a space can arrive as finish + commit(" ")
        // within the same batch, before the deferred finish callback runs.
        if (text == "\n" || text == "\r" || text == "\r\n") {
            enter()
            return
        }
        if (finishing && text == " ") finish()
        finishing = false
        composing = ""
        if (text.isEmpty()) return
        if (failed) {
            warn("请先处理未送达的文字")
            return
        }
        // A literal command typed with a toolbar modifier must remain a
        // command (Ctrl+C), unlike a committed Chinese word or emoji.
        if (text.length == 1 && (input.active(Ctrl) || input.active(Alt) ||
                input.active(Shift) || input.active(Win))) {
            val keys = symbolKey(text.single().lowercaseChar())
            if (keys.isNotEmpty()) {
                if (keys.size == 1) input.keyTap(keys.single()) else input.chord(keys)
                return
            }
        }
        if (!validLine(text)) {
            warn("仅支持单行文字，每次最多 1024 个字符")
            // An invalid paste must never submit the previous desktop text.
            pending = ""
        } else if (!input.commit(text)) {
            pending = text
            warn("文字未送达，请重试或改用电脑键盘")
        }
    }

    val retryable get() = !pending.isNullOrEmpty()

    fun retry() {
        val text = pending ?: return
        if (text.isNotEmpty() && input.enabled && input.commit(text)) pending = null
    }

    fun discard() {
        pending = null
        stage("")
    }

    fun erase(before: Int, after: Int) {
        if (!input.enabled || failed || before < 0 || after < 0) return
        if (composing.isNotEmpty()) {
            val count = composing.codePointCount(0, composing.length)
            stage(composing.substring(0, composing.offsetByCodePoints(0, (count - before).coerceAtLeast(0))))
            return
        }
        // Some IMEs request a context reset using unbounded sentinel lengths.
        // There is no mirrored context to clear. Do not erase remote documents.
        if (before > 32 || after > 32) return
        repeat(before) { input.keyTap(8) }
        repeat(after) { input.keyTap(46) }
    }
}

// Keep the editable buffer restricted to the IME's preedit. BaseInputConnection
// also routes modern commitText and setComposingText overloads through these
// implementations. A retired connection cannot deliver even a queued finish.
internal class PhoneEditor(
    context: Context,
    private val typing: PhoneTyping,
    private val active: () -> Boolean
) : View(context) {
    private val manager = context.getSystemService(InputMethodManager::class.java)
    private var current: Connection? = null
    private var released = false

    init {
        isFocusableInTouchMode = true
        isSaveEnabled = false
        importantForAutofill = IMPORTANT_FOR_AUTOFILL_NO_EXCLUDE_DESCENDANTS
        importantForAccessibility = IMPORTANT_FOR_ACCESSIBILITY_NO
    }

    private fun ready() = !released && isAttachedToWindow && hasWindowFocus() && isFocused && active()

    fun show() {
        if (released || !isAttachedToWindow || !active()) return
        requestFocus()
        post { if (ready()) manager.showSoftInput(this, 0) }
    }

    override fun onAttachedToWindow() {
        super.onAttachedToWindow()
        post { show() }
    }

    fun hide() {
        current = null
        windowToken?.let { manager.hideSoftInputFromWindow(it, 0) }
        clearFocus()
    }

    fun release() {
        released = true
        hide()
        typing.discard()
    }

    override fun onCheckIsTextEditor() = true

    override fun onCreateInputConnection(outAttrs: EditorInfo): InputConnection? {
        if (released || !active()) return null
        outAttrs.inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_MULTI_LINE
        outAttrs.imeOptions = EditorInfo.IME_ACTION_NONE or EditorInfo.IME_FLAG_NO_ENTER_ACTION or
            EditorInfo.IME_FLAG_NO_PERSONALIZED_LEARNING or EditorInfo.IME_FLAG_NO_FULLSCREEN or
            EditorInfo.IME_FLAG_NO_EXTRACT_UI
        outAttrs.initialSelStart = 0
        outAttrs.initialSelEnd = 0
        typing.stage("")
        val connection = if (Build.VERSION.SDK_INT >= 34) ModernConnection() else Connection()
        return connection.also { current = it }
    }

    override fun onKeyDown(keyCode: Int, event: KeyEvent): Boolean =
        current?.sendKeyEvent(event) == true || super.onKeyDown(keyCode, event)

    @RequiresApi(34)
    private inner class ModernConnection : Connection() {
        override fun replaceText(start: Int, end: Int, text: CharSequence, newCursorPosition: Int,
                                 textAttribute: TextAttribute?): Boolean {
            val local = typing.composing
            val from = minOf(start, end)
            val to = maxOf(start, end)
            // Only the preedit is owned here. Reject stale autocorrections
            // for a previously committed word on the remote desktop.
            if (from < 0 || to > local.length) return false
            return commitText(local.replaceRange(from, to, text), newCursorPosition)
        }
    }

    private open inner class Connection : BaseInputConnection(this@PhoneEditor, true) {
        private var revision = 0
        private var batchDepth = 0
        private var finishRevision = -1
        private fun accepting() = current === this && ready()

        override fun beginBatchEdit(): Boolean {
            if (!accepting()) return false
            batchDepth++
            return true
        }

        override fun endBatchEdit(): Boolean {
            if (batchDepth == 0) return false
            if (--batchDepth == 0 && accepting()) {
                if (finishRevision == revision) scheduleFinish()
                updateSelection()
            }
            return batchDepth > 0
        }

        private fun updateSelection() {
            val buffer = editable ?: return
            manager.updateSelection(this@PhoneEditor, Selection.getSelectionStart(buffer),
                Selection.getSelectionEnd(buffer), getComposingSpanStart(buffer), getComposingSpanEnd(buffer))
        }

        private fun sync() {
            val buffer = editable ?: return
            if (typing.composing.isEmpty()) {
                removeComposingSpans(buffer)
                buffer.clear()
                Selection.setSelection(buffer, 0)
                if (batchDepth == 0) updateSelection()
            } else {
                // BaseInputConnection wraps this replacement in a batch.
                super.setComposingText(typing.composing, 1)
            }
        }

        override fun setComposingText(text: CharSequence, newCursorPosition: Int): Boolean {
            if (!accepting()) return false
            revision++
            typing.stage(text.toString())
            sync()
            return true
        }

        override fun commitText(text: CharSequence, newCursorPosition: Int): Boolean {
            if (!accepting()) return false
            revision++
            typing.commit(text.toString())
            sync()
            return true
        }

        override fun commitCompletion(text: CompletionInfo): Boolean = commitText(text.text, 1)

        override fun finishComposingText(): Boolean {
            if (!accepting() || typing.composing.isEmpty()) return true
            // Some IMEs finalize an English word using finish alone. Others
            // end the old preedit just before committing its replacement.
            typing.requestFinish()
            finishRevision = ++revision
            if (batchDepth == 0) scheduleFinish()
            return true
        }

        private fun scheduleFinish() {
            // The IME runs in another process. A simple post can execute
            // between finishComposingText and commitText, leaking the pinyin.
            // Wait for the outer batch and allow adjacent unbatched calls to
            // replace preedit too. Explicit commits are never delayed.
            val token = finishRevision
            postDelayed({
                if (accepting() && batchDepth == 0 && token == revision && token == finishRevision) {
                    finishRevision = -1
                    typing.finish()
                    sync()
                }
            }, 45L)
        }

        override fun closeConnection() {
            if (current === this) {
                current = null
                typing.stage("")
            }
            // This invokes finishComposingText(), which must stay inert.
            super.closeConnection()
        }

        override fun deleteSurroundingText(beforeLength: Int, afterLength: Int): Boolean {
            if (!accepting()) return false
            revision++
            typing.erase(beforeLength, afterLength)
            sync()
            return true
        }

        override fun deleteSurroundingTextInCodePoints(beforeLength: Int, afterLength: Int) =
            deleteSurroundingText(beforeLength, afterLength)

        override fun performEditorAction(actionCode: Int): Boolean {
            if (!accepting()) return false
            typing.enter()
            sync()
            return true
        }

        override fun sendKeyEvent(event: KeyEvent): Boolean {
            if (!accepting()) return false
            if (event.action != KeyEvent.ACTION_DOWN) return true
            when (event.keyCode) {
                KeyEvent.KEYCODE_ENTER, KeyEvent.KEYCODE_NUMPAD_ENTER -> if (event.repeatCount == 0) {
                    typing.enter(event.isShiftPressed)
                    sync()
                }
                KeyEvent.KEYCODE_DEL -> deleteSurroundingText(1, 0)
                KeyEvent.KEYCODE_FORWARD_DEL -> deleteSurroundingText(0, 1)
                else -> {
                    val code = event.unicodeChar
                    if (code < 32 || !Character.isValidCodePoint(code)) return false
                    commitText(String(Character.toChars(code)), 1)
                }
            }
            return true
        }
    }
}
