package com.smartremote.lan

import android.os.Handler
import android.os.Looper

/** One object per connection attempt. Even a queued callback retains this identity. */
internal class NativeSession(
    private val notify: (NativeSession, Int, Int) -> Unit,
    private val resized: (NativeSession, Int, Int) -> Unit
) {
    companion object {
        init { System.loadLibrary("smartremote") }
        const val WAITING = 1
        const val VIEWING = 2
        const val LATENCY = 3
        const val BLOCKED = 4
        const val AUDIO_STOPPED = 5
        const val ENDED = 6
        const val ROUTE_READY = 7
        const val AUDIO_FAILED = 8 // local device, independent of video
        const val DESKTOP_LOCK = 9
        const val CURSOR_SHAPE = 10
        const val PUNCH_LOST = 12 // sr_end
    }

    private val main = Handler(Looper.getMainLooper())
    private var handle = 0L
    private val sound = AudioOutput { event(AUDIO_FAILED, 0) }
    val video = VideoOutput(
        { w, h -> main.post { if (handle != 0L) resized(this, w, h) } },
        { id, ok -> main.post { if (handle != 0L) decoded(handle, id, ok) } }
    )

    @Suppress("unused") // JNI worker
    private fun event(kind: Int, value: Int) {
        if (kind == AUDIO_STOPPED || kind == ENDED) sound.close()
        if (kind == DESKTOP_LOCK && value == 1) sound.enable(false)
        main.post { if (handle != 0L) notify(this, kind, value) }
    }

    @Suppress("unused") // JNI worker
    private fun audio(pcm: ShortArray) = sound.submit(pcm)

    fun playAudio(enabled: Boolean) = sound.enable(enabled)

    @Suppress("unused") // JNI worker
    private fun frame(id: Long, bytes: ByteArray) = video.submit(id, bytes)

    fun open(ip: String, secret: ByteArray): Boolean {
        handle = start(ip.toByteArray(), secret)
        return handle != 0L
    }

    fun openRoute(ip: String, port: Int, key: ByteArray, token: ByteArray, punch: Boolean): Boolean {
        handle = startRoute(ip, port, key, token, punch)
        return handle != 0L
    }

    fun commitRoute() = commit(handle)

    fun close() {
        val old = handle
        handle = 0L
        stop(old)
        sound.close()
        video.close()
        // Worker never synchronously waits for UI work. Destroy joins it before
        // deleting the global ref. A pending TCP/TLS connect polls every 20 ms.
        destroy(old)
    }

    fun cancel() {
        sound.close()
        stop(handle)
    }
    fun setPaused(value: Boolean) = pause(handle, value)
    fun releaseAll() = release(handle)
    fun setLimit(height: Int) = limit(handle, height * 16 / 9, height)
    fun send(action: Int, code: Int, x: Int, y: Int, value: Int) = input(handle, action, code, x, y, value)
    fun sendText(line: String) = text(handle, line.toByteArray(Charsets.UTF_16BE))

    private external fun start(ip: ByteArray, code: ByteArray): Long
    private external fun startRoute(ip: String, port: Int, secret: ByteArray, token: ByteArray, punch: Boolean): Long
    private external fun commit(handle: Long)
    private external fun stop(handle: Long)
    private external fun destroy(handle: Long)
    private external fun decoded(handle: Long, id: Long, ok: Boolean)
    private external fun pause(handle: Long, paused: Boolean)
    private external fun release(handle: Long)
    private external fun limit(handle: Long, width: Int, height: Int)
    private external fun input(handle: Long, action: Int, code: Int, x: Int, y: Int, value: Int)
    private external fun text(handle: Long, data: ByteArray): Boolean
}
