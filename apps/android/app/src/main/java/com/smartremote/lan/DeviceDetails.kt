package com.smartremote.lan

import android.annotation.SuppressLint
import android.content.Context
import android.os.Build
import android.provider.Settings
import org.json.JSONObject
import java.security.MessageDigest

internal fun deviceLabel(value: String?) = value.orEmpty().trim().take(48).trimEnd()
    .takeIf { validName(it) && !it.equals("unknown", ignoreCase = true) }.orEmpty()

internal fun androidBrand(brand: String?, maker: String?): String {
    val actual = deviceLabel(brand).ifEmpty { deviceLabel(maker) }
    return when (actual.lowercase()) {
        "honor" -> "荣耀"
        "huawei" -> "华为"
        "xiaomi" -> "小米"
        "samsung" -> "三星"
        else -> actual
    }
}

// Keep the factory model visible. Only use a retail name for a verified mapping.
// https://developer.honor.com/cn/docs/game_center/guides/jieruzhinan/jixing
internal fun androidModel(brand: String, model: String?): String {
    val code = deviceLabel(model)
    return if (brand == "荣耀" && code.equals("ALI-AN00", true)) "X50 (ALI-AN00)" else code
}

internal fun androidName(brand: String = androidBrand(Build.BRAND, Build.MANUFACTURER),
                         model: String = androidModel(brand, Build.MODEL)): String {
    val short = model.removeSuffix(" (ALI-AN00)")
    return deviceLabel(if (short.startsWith(brand, ignoreCase = true)) short else "$brand $short")
        .ifEmpty { model.ifEmpty { "Android" } }
}

internal fun localDevice(context: Context): AccountDevice {
    val brand = androidBrand(Build.BRAND, Build.MANUFACTURER)
    val model = androidModel(brand, Build.MODEL)
    val tablet = context.resources.configuration.smallestScreenWidthDp >= 600
    return AccountDevice("", androidName(brand, model), true, false, false, "android",
        if (tablet) "tablet" else "phone", brand, model,
        deviceLabel("Android " + Build.VERSION.RELEASE).ifEmpty { "Android" })
}

// This identifier is only for reconciling directory entries after a reinstall.
// Keys, login tickets and session credentials never depend on it.
internal fun deviceLocator(pin: String, user: String, raw: String?): String? {
    val id = raw?.lowercase() ?: return null
    if (!id.matches(Regex("[0-9a-f]{1,16}")) || id.all { it == '0' } || id == "9774d56d682e549c") return null
    return MessageDigest.getInstance("SHA-256")
        .digest("SmartRemote/directory/android/v1/$pin/$user/$id".toByteArray()).hex()
}

@SuppressLint("HardwareIds") // Android 8+ app-signing-key/user/device scope, never uploaded verbatim.
internal fun addDeviceDetails(context: Context, profile: AccountState, login: JSONObject) {
    val device = localDevice(context)
    login.put("deviceType", device.deviceType).put("system", device.system)
    if (device.brand.isNotEmpty()) login.put("brand", device.brand)
    if (device.model.isNotEmpty()) login.put("model", device.model)
    val id = runCatching { Settings.Secure.getString(context.contentResolver, Settings.Secure.ANDROID_ID) }.getOrNull()
    deviceLocator(profile.pin, profile.user, id)?.let { login.put("deviceKey", it) }
}

internal fun directoryDevice(row: JSONObject, local: AccountDevice?, previous: AccountDevice?): AccountDevice {
    val id = row.getString("id")
    val name = row.getString("name")
    require(validHex.matches(id) && validName(name))
    val busy = row.getBoolean("busy")
    if (local?.id == id) return local.copy(name = name, busy = busy)
    val platform = deviceLabel(row.optString("platform")).lowercase()
    val mobile = platform in listOf("android", "ios", "harmonyos")
    val tag = row.optString("cover").takeIf { validHex.matches(it) }.orEmpty()
    val type = when (val value = row.optString("deviceType")) {
        "computer", "phone", "tablet" -> value
        else -> if (platform == "windows" || tag.isNotEmpty()) "computer" else ""
    }
    return AccountDevice(id, name, row.getBoolean("online"), busy,
        !mobile && row.optBoolean("canHost", true), platform, type,
        deviceLabel(row.optString("brand")), deviceLabel(row.optString("model")),
        deviceLabel(row.optString("system")), row.optString("number").takeIf { deviceNumber.matches(it) }.orEmpty(),
        previous?.takeIf { it.id == id && it.coverTag == tag && tag.isNotEmpty() }?.cover, tag)
}
