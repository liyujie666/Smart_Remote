package com.smartremote.lan

import androidx.compose.runtime.*
import java.util.UUID

internal enum class FeedbackType(val wire: String, val label: String, val prompt: String) {
    Issue("issue", "使用问题", "请描述遇到的问题，以及当时的操作步骤。"),
    Suggestion("suggestion", "功能建议", "希望增加什么功能？它能帮你解决什么问题？"),
    Other("other", "其他", "写下你想告诉我们的事。")
}

internal data class FeedbackRequest(val id: String, val kind: FeedbackType, val text: String)

// Main-thread state. Keep drafts in memory across tabs and temporary transport
// failures. Never send them automatically, or show them to a different account.
internal class Feedback {
    private var owner: Triple<String, String, String>? = null
    private var request: FeedbackRequest? = null
    var supported by mutableStateOf(false)
        private set
    var pending by mutableStateOf(false)
        private set
    var kind by mutableStateOf(FeedbackType.Issue)
        private set
    var draft by mutableStateOf("")
        private set
    var status by mutableStateOf("")
        private set
    val records = mutableStateListOf<FeedbackRequest>()

    fun connect(pin: String, user: String, device: String, available: Boolean) {
        val identity = Triple(pin, user, device)
        if (identity != owner) clear()
        owner = identity
        supported = available
    }

    fun edit(text: String, type: FeedbackType = kind) {
        if (pending || text.length > 500 || (draft == text && kind == type)) return
        status = ""
        draft = text
        kind = type
    }

    fun begin(): FeedbackRequest? {
        if (!supported || pending || draft.isBlank()) return null
        val body = draft.trim()
        val submission = request?.takeIf { it.kind == kind && it.text == body }
            ?: FeedbackRequest(UUID.randomUUID().toString().replace("-", ""), kind, body)
        request = submission
        pending = true
        status = ""
        return submission
    }

    fun result(id: String, accepted: Boolean, error: String): Boolean {
        val sent = request?.takeIf { it.id == id } ?: return false
        pending = false
        if (accepted) {
            if (records.size >= 20) records.removeAt(records.lastIndex)
            records.add(0, sent)
            request = null
            if (kind == sent.kind && draft.trim() == sent.text) {
                draft = ""
                kind = FeedbackType.Issue
                status = "已送达账号服务器，感谢你的反馈。"
            }
        } else if (kind == sent.kind && draft.trim() == sent.text) {
            status = error.ifBlank { "提交失败，请稍后重试。" }
        }
        return true
    }

    fun timeout() {
        if (!pending) return
        pending = false
        status = "未收到服务器确认，内容已保留，可重新提交。"
    }

    fun disconnect() {
        timeout()
        supported = false
    }

    fun clear() {
        owner = null
        request = null
        pending = false
        supported = false
        kind = FeedbackType.Issue
        draft = ""
        status = ""
        records.clear()
    }
}
