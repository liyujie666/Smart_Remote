package com.smartremote.lan

import android.graphics.Bitmap

/** Thread-confined fallback for decoders that require future input to display an IDR. */
internal class SoftwareAvc {
    private var handle = create().also { check(it != 0L) }

    fun decode(data: ByteArray, width: Int, height: Int): Bitmap {
        val output = Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888)
        if (handle == 0L || !render(handle, data, output)) {
            output.recycle()
            error("H.264 fallback decode failed")
        }
        return output
    }

    fun close() {
        if (handle != 0L) dispose(handle)
        handle = 0L
    }

    private external fun create(): Long
    private external fun render(handle: Long, data: ByteArray, output: Bitmap): Boolean
    private external fun dispose(handle: Long)
}
