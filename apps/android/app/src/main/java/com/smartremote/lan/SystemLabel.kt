package com.smartremote.lan

// The directory accepts both Qt's prettyProductName and mobile release strings.
// Strip editions, update names and build numbers only in the device list.
private val family = Regex(
    """^(?:Microsoft\s+)?(Windows Server|Windows?|Win|Android|iOS|iPadOS|macOS|Mac OS X|HarmonyOS|Linux)(?=\d|\W|$)""",
    RegexOption.IGNORE_CASE
)
private val release = Regex("""^\s*(?:version\s*|v)?(\d+)\b(?:\.(\d+))?""", RegexOption.IGNORE_CASE)
private val distribution = Regex("""^(.+?)\s+(\d+(?:\.\d+)?)\b""")

internal fun compactSystemLabel(system: String, platform: String): String {
    val text = system.trim()
    val match = family.find(text)
    val name = when ((match?.groupValues?.get(1) ?: platform.trim()).lowercase()) {
        "win", "windows", "window", "win32" -> "Windows"
        "windows server" -> "Windows Server"
        "android" -> "Android"
        "ios" -> "iOS"
        "ipados" -> "iPadOS"
        "macos", "mac os x", "mac", "osx" -> "macOS"
        "harmonyos" -> "HarmonyOS"
        "linux" -> "Linux"
        else -> platform.trim()
    }
    val suffix = if (match == null) text else text.drop(match.value.length)
    val version = release.find(suffix)
    if (version != null && name.isNotEmpty()) {
        val (major, minor) = version.destructured
        val number = if (name == "Windows" && major == "8" && minor == "1") "8.1" else major
        return "$name $number"
    }
    if (match == null && (name.isEmpty() || name == "Linux")) {
        distribution.find(text)?.let { return it.value }
    }
    return name.ifEmpty { text }
}
