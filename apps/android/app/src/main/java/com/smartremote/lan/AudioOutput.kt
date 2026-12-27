package com.smartremote.lan

import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioTrack
import android.os.Process
import android.os.SystemClock
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.TimeUnit

// One bounded queue per audible interval. Retiring it on mute, background,
// revocation or disconnect also retires any partially written PCM block.
internal class AudioOutput(private val failed: () -> Unit) {
    private class Block(val samples: ShortArray, val time: Long)
    private class Player {
        val queue = ArrayBlockingQueue<Block>(6)
        var started = false
    }

    @Volatile private var active: Player? = null
    private var closed = false

    @Synchronized fun enable(play: Boolean) {
        if (!play) active = null
        else if (!closed && active == null) active = Player()
    }

    @Synchronized fun close() {
        closed = true
        active = null
    }

    @Synchronized fun submit(pcm: ShortArray) {
        val player = active ?: return
        val block = Block(pcm, SystemClock.elapsedRealtime())
        if (!player.queue.offer(block)) {
            player.queue.poll()
            player.queue.offer(block)
        }
        if (!player.started) {
            player.started = true
            Thread({ render(player) }, "SR-audio").start()
        }
    }

    private fun output(): AudioTrack {
        val channels = AudioFormat.CHANNEL_OUT_STEREO
        val encoding = AudioFormat.ENCODING_PCM_16BIT
        val minimum = AudioTrack.getMinBufferSize(48_000, channels, encoding)
        check(minimum > 0)
        return AudioTrack.Builder()
            .setAudioAttributes(AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_MEDIA)
                .setContentType(AudioAttributes.CONTENT_TYPE_MOVIE).build())
            .setAudioFormat(AudioFormat.Builder().setSampleRate(48_000).setChannelMask(channels)
                .setEncoding(encoding).build())
            .setTransferMode(AudioTrack.MODE_STREAM)
            .setBufferSizeInBytes(maxOf(minimum, 4 * 480 * 4))
            .build()
    }

    private fun render(player: Player) {
        var track: AudioTrack? = null
        try {
            Process.setThreadPriority(Process.THREAD_PRIORITY_AUDIO)
            val device = output()
            track = device
            check(device.state == AudioTrack.STATE_INITIALIZED)
            if (active !== player) return
            device.play()
            while (active === player) {
                val block = player.queue.poll(10, TimeUnit.MILLISECONDS) ?: continue
                var offset = 0
                while (active === player && offset < block.samples.size &&
                    SystemClock.elapsedRealtime() - block.time < 80) {
                    val written = device.write(block.samples, offset, block.samples.size - offset,
                        AudioTrack.WRITE_NON_BLOCKING)
                    check(written >= 0)
                    if (written == 0) Thread.sleep(2) else offset += written
                }
            }
        } catch (_: Exception) {
            synchronized(this) {
                if (active === player) {
                    active = null
                    failed()
                }
            }
        } finally {
            runCatching { track?.pause() }
            runCatching { track?.flush() }
            track?.release()
        }
    }
}
