package com.smartremote.lan

import android.graphics.BitmapFactory
import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaCodecList
import android.media.MediaFormat
import android.os.Build
import android.os.Handler
import android.os.SystemClock
import android.util.Log
import android.view.Surface
import java.nio.ByteBuffer

/** Synchronous low-delay decoder. Windows sets max_b_frames=0 and supplies a full AU per frame. */
internal class VideoDecoder {
    private var codec: MediaCodec? = null
    private var software: SoftwareAvc? = null
    private var parameters: AvcPacket.Parameters? = null
    private var ptsUs = 0L

    fun decode(data: ByteArray, renderer: VideoRenderer, notifications: Handler): VideoSize {
        if (data[0] == 0xff.toByte() && data[1] == 0xd8.toByte()) {
            close()
            return jpeg(data, renderer)
        }
        val packet = AvcPacket.parse(data)
        val params = packet.parameters ?: checkNotNull(parameters)
        ptsUs += 16_667
        if (!params.sameAs(parameters)) {
            check(packet.idr)
            close()
            if (!startWithIdr(params, packet.sample, renderer.decoderSurface(notifications))) {
                // A buffered decoder can stall forever on the only frame of a static desktop.
                // A fresh software decoder must receive the full IDR, including SPS and PPS.
                software = SoftwareAvc()
            }
            parameters = params
        } else {
            codec?.let { decodeOne(it, packet.sample, params.size) }
        }
        val fallback = software
        if (fallback == null) {
            renderer.acquireAvc()
        } else {
            val image = fallback.decode(data, params.size.width, params.size.height)
            try {
                check(image.width == params.size.width && image.height == params.size.height)
                renderer.uploadBitmap(image)
            } finally {
                image.recycle()
            }
        }
        return params.size
    }

    private fun jpeg(data: ByteArray, renderer: VideoRenderer): VideoSize {
        require(data[data.lastIndex - 1] == 0xff.toByte() && data.last() == 0xd9.toByte())
        val options = BitmapFactory.Options().apply { inJustDecodeBounds = true }
        BitmapFactory.decodeByteArray(data, 0, data.size, options)
        require(options.outMimeType == "image/jpeg")
        val size = VideoSize(options.outWidth, options.outHeight)
        val bitmap = checkNotNull(BitmapFactory.decodeByteArray(data, 0, data.size))
        try {
            check(bitmap.width == size.width && bitmap.height == size.height)
            renderer.uploadBitmap(bitmap)
        } finally {
            bitmap.recycle()
        }
        return size
    }

    // A decoder which buffers a first IDR until the next frame cannot show a static desktop.
    // Retry only the independent first access unit, and only before releasing an output image.
    private fun startWithIdr(config: AvcPacket.Parameters, sample: ByteArray, surface: Surface): Boolean {
        val mime = MediaFormat.MIMETYPE_VIDEO_AVC
        val candidates = MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos.filter {
            !it.isEncoder && it.supportedTypes.contains(mime)
        }
        val software = candidates.firstOrNull {
            if (Build.VERSION.SDK_INT >= 29) it.isSoftwareOnly
            else it.name.startsWith("OMX.google.") || it.name.startsWith("c2.android.")
        }
        val size = config.size
        val first = candidates.firstOrNull {
            it.getCapabilitiesForType(mime).videoCapabilities?.isSizeSupported(size.width, size.height) == true
        } ?: candidates.firstOrNull()
        for (info in listOfNotNull(first, software).distinctBy { it.name }) {
            try {
                val format = MediaFormat.createVideoFormat(mime, size.width, size.height).apply {
                    setByteBuffer("csd-0", ByteBuffer.wrap(config.sps))
                    setByteBuffer("csd-1", ByteBuffer.wrap(config.pps))
                    setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, 4 * 1024 * 1024)
                    if (Build.VERSION.SDK_INT >= 30 && info.getCapabilitiesForType(mime)
                            .isFeatureSupported(MediaCodecInfo.CodecCapabilities.FEATURE_LowLatency)) {
                        setInteger(MediaFormat.KEY_LOW_LATENCY, 1)
                    }
                }
                val next = MediaCodec.createByCodecName(info.name)
                codec = next
                next.configure(format, surface, null, 0)
                next.start()
                decodeOne(next, sample, size)
                return true
            } catch (failure: Exception) {
                Log.w("SRVideo", "Decoder " + info.name + " failed to start", failure)
                close()
            }
        }
        return false
    }

    private fun decodeOne(decoder: MediaCodec, sample: ByteArray, size: VideoSize) {
        val input = decoder.dequeueInputBuffer(500_000)
        check(input >= 0)
        checkNotNull(decoder.getInputBuffer(input)).apply { clear(); put(sample) }
        decoder.queueInputBuffer(input, 0, sample.size, ptsUs, 0)
        val info = MediaCodec.BufferInfo()
        val deadline = SystemClock.elapsedRealtime() + if (parameters == null) 450L else 1000L
        while (SystemClock.elapsedRealtime() < deadline) {
            val index = decoder.dequeueOutputBuffer(info, 50_000)
            if (index < 0) continue // format notification or no frame yet
            check(info.presentationTimeUs == ptsUs &&
                info.flags and (MediaCodec.BUFFER_FLAG_CODEC_CONFIG or MediaCodec.BUFFER_FLAG_END_OF_STREAM) == 0)
            val format = decoder.getOutputFormat(index)
            fun dim(key: String, start: String, end: String): Int =
                if (format.containsKey(start) && format.containsKey(end)) {
                    format.getInteger(end) - format.getInteger(start) + 1
                } else format.getInteger(key)
            check(size.width == dim(MediaFormat.KEY_WIDTH, "crop-left", "crop-right") &&
                size.height == dim(MediaFormat.KEY_HEIGHT, "crop-top", "crop-bottom"))
            decoder.releaseOutputBuffer(index, true)
            return
        }
        error("Delayed AVC output")
    }

    fun close() {
        val old = codec
        codec = null
        parameters = null
        val fallback = software
        software = null
        old?.release()
        fallback?.close()
    }
}
