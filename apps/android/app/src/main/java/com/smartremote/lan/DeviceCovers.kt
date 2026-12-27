package com.smartremote.lan

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.os.Handler
import android.os.Looper
import org.json.JSONObject
import java.security.MessageDigest
import java.util.Base64
import java.util.concurrent.Executors

internal fun checkedCover(encoded: String, tag: String): ByteArray? {
    if (encoded.length !in 8..54616 || !validHex.matches(tag)) return null
    val jpeg = runCatching { Base64.getDecoder().decode(encoded) }.getOrNull() ?: return null
    if (jpeg.size !in 4..40960 || jpeg[0] != 0xff.toByte() || jpeg[1] != 0xd8.toByte() ||
        jpeg[jpeg.lastIndex - 1] != 0xff.toByte() || jpeg.last() != 0xd9.toByte()) return null
    return jpeg.takeIf { MessageDigest.getInstance("SHA-256").digest(it).hex() == tag }
}

private fun decodeCover(encoded: String, tag: String, small: Boolean): Bitmap? {
    val bytes = checkedCover(encoded, tag) ?: return null
    val options = BitmapFactory.Options().apply { inJustDecodeBounds = true }
    BitmapFactory.decodeByteArray(bytes, 0, bytes.size, options)
    if (options.outWidth != 640 || options.outHeight != 360 || options.outMimeType != "image/jpeg") return null
    options.inJustDecodeBounds = false
    options.inSampleSize = if (small) 2 else 1
    return BitmapFactory.decodeByteArray(bytes, 0, bytes.size, options)
}

// One request at a time, matching the Windows client's pacing. Never write
// desktop images to disk or reuse them across account sessions.
internal class DeviceCovers(private val rows: () -> List<AccountDevice>,
                            private val request: (String) -> Unit,
                            private val display: (AccountDevice) -> Unit) {
    private val main = Handler(Looper.getMainLooper())
    private val decoder = Executors.newSingleThreadExecutor { Thread(it, "SR cover") }
    private val failed = mutableMapOf<String, String>()
    private var pending: AccountDevice? = null
    private var decoding = false
    private var scheduled = false
    private val timeout = Runnable { pending?.let { finish(it, null) } }
    private val next = Runnable {
        scheduled = false
        if (pending != null) return@Runnable
        val device = rows().firstOrNull {
            it.coverTag.isNotEmpty() && it.cover == null && failed[it.id] != it.coverTag
        } ?: return@Runnable
        pending = device
        main.postDelayed(timeout, 8000)
        request(device.id)
    }

    fun update(retry: Boolean = false) {
        if (retry) failed.clear()
        else failed.keys.retainAll(rows().map { it.id }.toSet())
        if (pending == null && !scheduled) scheduled = main.postDelayed(next, 250)
    }

    fun receive(msg: JSONObject) {
        val device = pending ?: return
        if (decoding || msg.optString("id") != device.id) return
        decoding = true
        val jpeg = msg.optString("jpeg")
        val small = rows().indexOfFirst { it.id == device.id } >= 4
        decoder.execute {
            val bitmap = runCatching { decodeCover(jpeg, device.coverTag, small) }.getOrNull()
            main.post { if (pending === device) finish(device, bitmap) }
        }
    }

    private fun finish(device: AccountDevice, bitmap: Bitmap?) {
        main.removeCallbacks(timeout)
        pending = null
        decoding = false
        val row = rows().find { it.id == device.id && it.coverTag == device.coverTag }
        if (row != null) {
            if (bitmap != null) display(row.copy(cover = bitmap))
            else failed[device.id] = device.coverTag
        }
        update()
    }

    fun clear(close: Boolean = false) {
        main.removeCallbacks(next)
        scheduled = false
        main.removeCallbacks(timeout)
        failed.clear()
        pending = null
        decoding = false
        if (close) decoder.shutdown()
    }
}
