package com.smartremote.lan

import android.content.Context
import android.os.Bundle
import androidx.core.content.edit
import java.util.UUID

// The local id is scoped to this installation, Hub certificate and account.
// A return is a fresh call. It can restrict input, never carry a grant.
internal data class ReturnTarget(
    val viewer: String, val host: String, val viewOnly: Boolean, val muted: Boolean,
    val relayOnly: Boolean = false
) {
    val valid get() = viewer != host && validHex.matches(viewer) && validHex.matches(host)

    fun available(account: AccountState): AccountDevice? {
        if (!valid || !account.online || account.busy || account.id != viewer) return null
        return account.devices.firstOrNull { it.id == host && it.online && !it.busy && it.canHost }
    }

    companion object {
        fun capture(state: LanState, viewer: String, sameAccountHost: String?): ReturnTarget? {
            if (state.phase != Phase.Viewing || sameAccountHost == null) return null
            return ReturnTarget(viewer, sameAccountHost, state.viewOnly, state.muted).takeIf { it.valid }
        }
    }
}

// onStop and the socket callbacks can be dispatched on opposite sides of
// onStart. A new desktop heartbeat confirms that the old connection survived.
internal class BackgroundWindow {
    private var pending = false
    fun hide(viewing: Boolean) { if (viewing) pending = true }
    fun clear() { pending = false }
    fun recoverable(reason: Int): Boolean = pending && when (reason) {
        3, 5, 8, 9, 10, NativeSession.PUNCH_LOST -> true // network, timeout, decoder, backlog, EOF, P2P
        else -> false
    }
    fun hubLost(retryable: Boolean) = pending && retryable
}

// Only Android restoring this Activity's own task can supply the target.
// Persist just a revocable marker so an End received *after* onSaveInstanceState
// also invalidates the system's now-stale snapshot if the process is killed.
internal class RemoteTask(context: Context) {
    private val prefs = context.getSharedPreferences("remote-task", Context.MODE_PRIVATE)
    private val key = "smartremote.return"

    fun save(out: Bundle, target: ReturnTarget) {
        val marker = UUID.randomUUID().toString()
        prefs.edit { putString(key, marker) }
        out.putBundle(key, Bundle().apply {
            putString("marker", marker)
            putString("viewer", target.viewer)
            putString("host", target.host)
            putBoolean("viewOnly", target.viewOnly)
            putBoolean("muted", target.muted)
            putBoolean("relayOnly", target.relayOnly)
        })
    }

    fun consume(saved: Bundle?): ReturnTarget? {
        val data = saved?.getBundle(key)
        val marker = prefs.getString(key, null)
        invalidate()
        if (marker == null || data == null || data.getString("marker") != marker) return null
        return ReturnTarget(data.getString("viewer").orEmpty(), data.getString("host").orEmpty(),
            data.getBoolean("viewOnly", true), data.getBoolean("muted", true),
            data.getBoolean("relayOnly")).takeIf { it.valid }
    }

    fun invalidate() {
        if (prefs.contains(key)) prefs.edit { remove(key) }
    }
}
