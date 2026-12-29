package com.smartremote.lan

import android.content.Context
import android.content.SharedPreferences
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import kotlin.properties.ReadWriteProperty
import kotlin.reflect.KProperty

// Only explicit choices belong here. In particular, a host's grant, a lost
// window focus or a playback failure must never change the next session.
internal class RemotePreferences(
    saved: Map<String, *>, private val write: (String, Any?) -> Unit
) {
    constructor(context: Context) : this(context.getSharedPreferences("remote-input", Context.MODE_PRIVATE))

    private constructor(prefs: SharedPreferences) : this(prefs.all, { key, value ->
        val edit = prefs.edit()
        when (value) {
            null -> edit.remove(key)
            is Boolean -> edit.putBoolean(key, value)
            is Int -> edit.putInt(key, value)
            else -> error("Unsupported remote setting")
        }
        edit.apply()
    })

    // Changing a preference updates Compose immediately, including after a
    // rotation. Do not write defaults or rewrite other settings on disposal.
    private fun <T> option(key: String, initial: T) = object : ReadWriteProperty<Any?, T> {
        private var current by mutableStateOf(initial)
        override fun getValue(thisRef: Any?, property: KProperty<*>) = current
        override fun setValue(thisRef: Any?, property: KProperty<*>, value: T) {
            if (current == value) return
            current = value
            write(key, value)
        }
    }

    var keepOnline by option("keepOnline", saved["keepOnline"] as? Boolean ?: true)
    var directLandscape by option("directLandscape", saved["directLandscape"] as? Boolean ?: false)
    var directPortrait by option("directPortrait", saved["directPortrait"] as? Boolean ?: false)
    var fit by option("fit", saved["fit"] as? Boolean ?: true)
    var buttons by option("buttons", saved["buttons"] as? Boolean ?: true)
    var floating by option("floating", saved["floating"] as? Boolean ?: false)
    var mini by option("mini", saved["mini"] as? Boolean ?: false)
    var collapsed by option("collapsed", saved["collapsed"] as? Boolean ?: false)
    var muted by option("muted", saved["muted"] as? Boolean ?: false)
    var paused by option("paused", saved["paused"] as? Boolean ?: false)
    var limit by option("limit", (saved["limit"] as? Int)?.takeIf { it in listOf(720, 1080, 1440) } ?: 1080)
    // Null leaves orientation to the sensor. Keep the legacy preference key
    // so an explicit choice of system/custom keyboard survives upgrading.
    var landscape by option("landscape", saved["landscape"] as? Boolean)
    var landscapeSystem by option("landscapeSystem", saved["landscapeSystem"] as? Boolean)
}
