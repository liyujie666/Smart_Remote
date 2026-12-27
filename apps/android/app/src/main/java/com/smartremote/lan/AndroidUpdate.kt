package com.smartremote.lan

import org.json.JSONArray
import org.json.JSONObject
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.IOException
import java.io.OutputStream
import java.math.BigInteger
import java.net.URI
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.security.KeyFactory
import java.security.MessageDigest
import java.security.PublicKey
import java.security.Signature
import java.security.spec.RSAPublicKeySpec
import java.util.Base64
import java.util.concurrent.CancellationException
import javax.net.ssl.HttpsURLConnection

internal const val PRIMARY = "https://47.93.200.196/smartremote/releases/"
internal const val GITHUB = "https://github.com/liyujie666/Smart_Remote/releases/"
internal const val RELEASES = "https://api.github.com/repos/liyujie666/Smart_Remote/releases?per_page=100"
internal const val RELEASE_ATOM = "https://github.com/liyujie666/Smart_Remote/releases.atom"
internal const val ANDROID_MANIFEST = "SmartRemote-Android.json"
private const val MANIFEST_LIMIT = 32 * 1024
private val versionPattern = Regex("""[0-9]{1,5}\.[0-9]{1,5}\.[0-9]{1,5}(-[A-Za-z0-9][A-Za-z0-9.-]{0,31})?""")

internal fun releasePublicKey(): PublicKey {
    val blob = ByteBuffer.wrap(Base64.getDecoder().decode(BuildConfig.UPDATE_KEY)).order(ByteOrder.LITTLE_ENDIAN)
    // BCRYPT_RSAPUBLIC_BLOB has a little-endian header and big-endian integers.
    require(blob.int == 0x31415352 && blob.int == 3072 && blob.int == 3 && blob.int == 384)
    require(blob.int == 0 && blob.int == 0 && blob.remaining() == 387)
    val exponent = BigInteger(1, ByteArray(3).also { blob.get(it) })
    val modulus = BigInteger(1, ByteArray(384).also { blob.get(it) })
    return KeyFactory.getInstance("RSA").generatePublic(RSAPublicKeySpec(modulus, exponent))
}

internal data class AndroidRelease(val version: String, val versionCode: Int, val notes: String,
                                   val size: Long, val sha256: String) {
    val fileName get() = "SmartRemote-Android-$version.apk"
    fun newerThan(currentCode: Int) = versionCode > currentCode

    fun verified(file: File): Boolean {
        if (!file.isFile || file.length() != size) return false
        val digest = MessageDigest.getInstance("SHA-256")
        file.inputStream().use { input ->
            val buffer = ByteArray(64 * 1024)
            while (true) {
                val count = input.read(buffer)
                if (count < 0) break
                digest.update(buffer, 0, count)
            }
        }
        return digest.digest().hex() == sha256
    }
}

internal fun androidRelease(bytes: ByteArray, key: PublicKey, expectedTag: String? = null): AndroidRelease {
    require(bytes.size in 1..MANIFEST_LIMIT)
    val envelope = JSONObject(bytes.decodeToString(throwOnInvalidSequence = true))
    val payload = Base64.getDecoder().decode(envelope.get("payload") as String)
    val signature = Base64.getDecoder().decode(envelope.get("signature") as String)
    require(signature.size == 384 && Signature.getInstance("SHA256withRSA").run {
        initVerify(key)
        update(payload)
        verify(signature)
    })
    val data = JSONObject(payload.decodeToString(throwOnInvalidSequence = true))
    require(data.get("format") == "SmartRemote/android/1")
    val version = data.get("version") as String
    require(versionPattern.matches(version) && (expectedTag == null || expectedTag == "android-v$version"))
    val code = data.get("versionCode") as Int
    val notes = data.get("notes") as String
    val apk = data.getJSONObject("apk")
    val size = apk.get("size") as Int
    val hash = apk.get("sha256") as String
    require(code > 0 && notes.length <= 2048 && size in 1..256 * 1024 * 1024)
    require(hash.matches(Regex("[0-9a-f]{64}")))
    return AndroidRelease(version, code, notes, size.toLong(), hash)
}

// GitHub's latest endpoint excludes Android prereleases. Never follow a URL supplied by the list.
internal fun androidTag(bytes: ByteArray): String {
    val list = JSONArray(bytes.decodeToString(throwOnInvalidSequence = true))
    for (i in 0 until list.length()) {
        val row = list.getJSONObject(i)
        val tag = row.optString("tag_name")
        if (row.optBoolean("draft") || !tag.startsWith("android-v") ||
            !versionPattern.matches(tag.removePrefix("android-v"))) continue
        val assets = row.optJSONArray("assets") ?: continue
        if ((0 until assets.length()).any { assets.getJSONObject(it).optString("name") == ANDROID_MANIFEST })
            return tag
    }
    throw IOException("No Android release")
}

// Unauthenticated API requests may be rate-limited. The feed includes prereleases too.
// We only consume the tag in a GitHub entry ID, not links or markup from the release notes.
internal fun androidAtomTag(bytes: ByteArray): String {
    val ids = Regex("""<id>tag:github\.com,2008:Repository/[0-9]+/(android-v([^<]{1,50}))</id>""")
    return ids.findAll(bytes.decodeToString(throwOnInvalidSequence = true))
        .firstOrNull { versionPattern.matches(it.groupValues[2]) }?.groupValues?.get(1)
        ?: throw IOException("No Android release in feed")
}

internal fun trustedAsset(uri: URI): Boolean =
    uri.scheme == "https" && uri.port in listOf(-1, 443) && uri.rawUserInfo == null &&
        uri.host in setOf("release-assets.githubusercontent.com", "objects.githubusercontent.com")

internal fun interface UpdateTransfer {
    fun get(url: String, receive: (ByteArray, Int) -> Unit)
}

internal fun fetchUpdate(url: String, receive: (ByteArray, Int) -> Unit) {
    var target = URI(url)
    repeat(4) {
        val request = target.toURL().openConnection() as HttpsURLConnection
        try {
            request.instanceFollowRedirects = false
            request.useCaches = false
            request.connectTimeout = 5_000
            request.readTimeout = 15_000
            request.setRequestProperty("User-Agent", "SmartRemote-Android/" + BuildConfig.VERSION_NAME)
            request.setRequestProperty("Accept-Encoding", "identity")
            when (request.responseCode) {
                200 -> {
                    request.inputStream.use { input ->
                        val buffer = ByteArray(64 * 1024)
                        while (true) {
                            val n = input.read(buffer)
                            if (n < 0) return
                            receive(buffer, n)
                        }
                    }
                }
                301, 302, 303, 307, 308 -> {
                    val location = request.getHeaderField("Location") ?: throw IOException()
                    val next = target.resolve(location)
                    require(url.startsWith(GITHUB) && trustedAsset(next))
                    target = next
                }
                else -> throw IOException("Update source unavailable")
            }
        } finally {
            request.disconnect()
        }
    }
    throw IOException("Redirect limit")
}

internal class UpdateStorageError : Exception()

// One transfer at a time. Only network failures retry, never a bad signature, size or hash.
internal class AndroidFeed(
    private val transfer: UpdateTransfer = UpdateTransfer(::fetchUpdate),
    private val key: PublicKey = releasePublicKey(),
    private val active: () -> Boolean = { true }
) {
    private fun ensureActive() {
        if (!active()) throw CancellationException()
    }

    private fun read(url: String, limit: Int = MANIFEST_LIMIT): ByteArray {
        ensureActive()
        val buffer = ByteArrayOutputStream()
        transfer.get(url) { chunk, n ->
            ensureActive()
            require(buffer.size() + n <= limit)
            buffer.write(chunk, 0, n)
        }
        return buffer.toByteArray()
    }

    fun check(): AndroidRelease {
        val primary = try {
            read(PRIMARY + "latest/download/" + ANDROID_MANIFEST)
        } catch (_: IOException) {
            val tag = try {
                androidTag(read(RELEASES, 8 * 1024 * 1024))
            } catch (_: IOException) {
                androidAtomTag(read(RELEASE_ATOM, 1024 * 1024))
            }
            return androidRelease(read(GITHUB + "download/$tag/" + ANDROID_MANIFEST), key, tag)
        }
        return androidRelease(primary, key)
    }

    fun download(release: AndroidRelease, destination: File, progress: (Int) -> Unit) {
        val path = "download/android-v" + release.version + "/" + release.fileName
        var complete = false
        try {
            try {
                downloadFrom(PRIMARY + path, release, destination, progress)
            } catch (_: IOException) {
                downloadFrom(GITHUB + path, release, destination, progress)
            }
            ensureActive()
            require(local { release.verified(destination) })
            complete = true
        } finally {
            if (!complete) destination.delete()
        }
    }

    private inline fun <T> local(operation: () -> T): T = try {
        operation()
    } catch (_: IOException) {
        throw UpdateStorageError()
    }

    private fun downloadFrom(url: String, release: AndroidRelease, file: File, progress: (Int) -> Unit) {
        ensureActive()
        var received = 0L
        var percent = 0
        progress(percent)
        val output: OutputStream = local { file.outputStream() }
        try {
            transfer.get(url) { chunk, n ->
                ensureActive()
                received += n
                require(received <= release.size)
                local { output.write(chunk, 0, n) }
                val current = (received * 100 / release.size).toInt()
                if (current != percent) {
                    percent = current
                    progress(current)
                }
            }
        } finally {
            local { output.close() }
        }
        require(received == release.size)
    }
}
