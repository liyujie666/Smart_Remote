package com.smartremote.lan

import android.graphics.Bitmap
import java.net.Inet4Address
import java.net.NetworkInterface
import javax.crypto.Mac
import javax.crypto.spec.SecretKeySpec

object DefaultHub {
    const val SERVER = "47.93.200.196:45875"
    const val PIN = "1dee7d9580829e39dc9f1c0cf0aabe00010493105f673e2b07bdcc5489fc4c82"
}

data class AccountState(
    val online: Boolean = false, val busy: Boolean = false,
    val user: String = "", val name: String = androidName(),
    val server: String = DefaultHub.SERVER, val pin: String = DefaultHub.PIN,
    val remember: Boolean = true, val number: String = "", val devices: List<AccountDevice> = emptyList(),
    val error: String = "", val id: String = "", val localDevice: AccountDevice? = null
)

data class AccountDevice(val id: String, val name: String, val online: Boolean, val busy: Boolean,
                         val canHost: Boolean, val platform: String,
                         val deviceType: String = "", val brand: String = "", val model: String = "",
                         val system: String = "", val number: String = "",
                         val cover: Bitmap? = null, val coverTag: String = "")

internal val validHex = Regex("[0-9a-f]{64}")
internal val deviceNumber = Regex("[1-9][0-9]{8}")
private val unsafe = Regex("[\\p{Cc}\\p{Cf}\\p{Zl}\\p{Zp}<>&]")
internal fun validName(s: String) = s.length in 1..48 && s == s.trim() && !unsafe.containsMatchIn(s) &&
    s.toByteArray().decodeToString() == s

internal fun endpoint(value: String): String? {
    val address = value.trim().lowercase()
    val host = address.substringBefore(':')
    val port = address.substringAfter(':', "45875")
    if (host.length !in 1..253 || !port.matches(Regex("[0-9]{1,5}")) ||
        port.toInt() !in 1..65535) return null
    if (host.all { it.isDigit() || it == '.' }) {
        if (ipv4(host) == null) return null
    } else if (host.split('.').any {
        it.length !in 1..63 || it.startsWith('-') || it.endsWith('-') || !it.matches(Regex("[a-z0-9-]+"))
    }) return null
    return host + ":" + port.toInt()
}

internal fun ByteArray.hex(): String = buildString(size * 2) {
    val digits = "0123456789abcdef"
    for (b in this@hex) {
        append(digits[(b.toInt() ushr 4) and 15])
        append(digits[b.toInt() and 15])
    }
}

internal fun String.bytes32(): ByteArray {
    require(validHex.matches(this))
    return ByteArray(32) { substring(it * 2, it * 2 + 2).toInt(16).toByte() }
}

private fun ipv4(s: String): Int? {
    val parts = s.split('.')
    if (parts.size != 4) return null
    var ip = 0
    for (part in parts) {
        val n = part.toIntOrNull() ?: return null
        if (n !in 0..255 || n.toString() != part) return null
        ip = (ip shl 8) or n
    }
    return ip
}

internal fun localIp(s: String): Boolean {
    val ip = ipv4(s) ?: return false
    return ip ushr 24 == 10 || ip ushr 20 == 0xac1 ||
        ip ushr 16 == 0xc0a8 || ip ushr 16 == 0xa9fe
}

internal data class Subnet(val address: String, val prefix: Int) {
    fun accepts(ip: String): Boolean {
        if (prefix !in 1..32 || !localIp(ip) || !localIp(address) || address == ip) return false
        return (ipv4(ip)!! xor ipv4(address)!!) ushr (32 - prefix) == 0
    }
}

internal fun localNetworks(): List<Subnet> = runCatching {
    NetworkInterface.getNetworkInterfaces().toList().filter { it.isUp && !it.isLoopback }
        .flatMap { it.interfaceAddresses }
        .filter { it.address is Inet4Address }
        .map { Subnet(it.address.hostAddress.orEmpty(), it.networkPrefixLength.toInt()) }
}.getOrDefault(emptyList())

internal fun candidates(server: String, observed: String, addresses: List<String>,
                        networks: List<Subnet>): List<String> =
    addresses.take(16).distinct().filter { address ->
        localIp(address) && networks.none { it.address == address } &&
            ((address == observed && localIp(server)) || networks.any { it.accepts(address) })
    }.sortedByDescending { it == observed }

// Same role binding as Profiles::sessionKey on Windows. This client is always the viewer.
internal fun desktopKey(shared: ByteArray, salt: ByteArray, sid: String, host: String, viewer: String): ByteArray {
    require(shared.size == 32 && salt.size == 32 && shared.any { it != 0.toByte() } &&
        validHex.matches(sid) && validHex.matches(host) && validHex.matches(viewer) && host != viewer)
    val mac = Mac.getInstance("HmacSHA256")
    mac.init(SecretKeySpec(salt, "HmacSHA256"))
    val prk = mac.doFinal(shared)
    try {
        mac.init(SecretKeySpec(prk, "HmacSHA256"))
        return mac.doFinal(("SmartRemote/desktop/1/" + sid + host + viewer + '\u0001').toByteArray())
    } finally {
        prk.fill(0)
    }
}
