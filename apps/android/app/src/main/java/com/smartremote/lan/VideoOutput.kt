package com.smartremote.lan

import android.graphics.SurfaceTexture
import android.os.Handler
import android.os.HandlerThread
import android.util.Log
import android.view.TextureView

/**
 * One instance per session. submit takes ownership of the JNI byte array. A successful
 * return only admits the frame to the FIFO. onFrame(id, true) is the sole completion.
 * The native caller ends the session on rejection or any onFrame(id, false).
 */
class VideoOutput(
    private val onSize: (Int, Int) -> Unit,
    private val onFrame: (Long, Boolean) -> Unit
) {
    private val worker = HandlerThread("SR-video").apply { start() }
    private val events = HandlerThread("SR-texture").apply { start() }
    private val queue = Handler(worker.looper)
    private val notifications = Handler(events.looper)
    private val decoder = VideoDecoder()
    private var renderer: VideoRenderer? = null
    private var lastSize: VideoSize? = null
    private var inFlight = 0
    private var lastId = 0L
    @Volatile private var closed = false
    @Volatile private var target: VideoTarget? = null

    @Synchronized
    fun submit(id: Long, bytes: ByteArray): Boolean {
        if (closed || inFlight >= 12 || id <= lastId || bytes.size !in 4..4 * 1024 * 1024) return false
        inFlight++
        lastId = id
        return queue.post {
            process(id) {
                val gl = renderer ?: VideoRenderer { if (closed) null else target }.also {
                    renderer = it
                    it.open()
                }
                val size = decoder.decode(bytes, gl, notifications)
                gl.draw()
                synchronized(this) {
                    if (!closed) {
                        if (size != lastSize) onSize(size.width, size.height)
                        lastSize = size
                        inFlight--
                        onFrame(id, true)
                    }
                }
            }
        }
    }

    private inline fun process(id: Long, operation: () -> Unit) {
        if (closed) return
        try {
            operation()
        } catch (error: Exception) {
            fail(id, error)
        } catch (error: OutOfMemoryError) {
            fail(id, error)
        }
    }

    @Synchronized
    private fun fail(id: Long, error: Throwable) {
        if (closed) return
        Log.e("SRVideo", "Could not decode or display desktop", error)
        close()
        onFrame(id, false)
    }

    @Synchronized
    fun close() {
        if (closed) return
        closed = true
        target = null
        queue.removeCallbacksAndMessages(null)
        queue.post {
            try {
                decoder.close()
            } finally {
                renderer?.close()
                renderer = null
                events.quit()
                worker.quit()
            }
        }
    }

    // Main thread only. A detached listener cannot replace a newer window or stop its output.
    private var view: TextureView? = null
    private var current: VideoTarget? = null
    private var visible = true
    private val redraw = Runnable { process(0) { renderer?.draw() } }

    fun setVisible(visible: Boolean) {
        this.visible = visible
        updateTarget(current)
    }

    private fun updateTarget(value: VideoTarget?) {
        current = value
        if (closed) return
        target = if (visible) value else null
        queue.removeCallbacks(redraw)
        queue.post(redraw)
    }

    fun attach(view: TextureView) {
        if (closed || this.view === view) return
        this.view?.let(::detach)
        this.view = view
        view.surfaceTextureListener = object : TextureView.SurfaceTextureListener {
            override fun onSurfaceTextureAvailable(surface: SurfaceTexture, width: Int, height: Int) {
                if (this@VideoOutput.view === view) updateTarget(VideoTarget(surface, width, height))
            }

            override fun onSurfaceTextureSizeChanged(surface: SurfaceTexture, width: Int, height: Int) {
                onSurfaceTextureAvailable(surface, width, height)
            }

            override fun onSurfaceTextureDestroyed(surface: SurfaceTexture): Boolean {
                if (current?.texture === surface) updateTarget(null)
                return true
            }

            override fun onSurfaceTextureUpdated(surface: SurfaceTexture) = Unit
        }
        view.surfaceTexture?.let { updateTarget(VideoTarget(it, view.width, view.height)) }
    }

    fun detach(view: TextureView) {
        if (this.view !== view) return
        view.surfaceTextureListener = null
        this.view = null
        updateTarget(null)
    }
}
