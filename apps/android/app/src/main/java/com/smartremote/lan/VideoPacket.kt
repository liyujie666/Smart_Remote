package com.smartremote.lan

/** Same portrait/landscape bounds as codec::frameSize and VideoDecoder on Windows. */
internal data class VideoSize(val width: Int, val height: Int) {
    init {
        require(minOf(width, height) in 1..1440 && maxOf(width, height) <= 2560)
    }
}

/**
 * One SR/2 Frame contains a complete JPEG or one Annex B access unit.
 * Keep CSD out of the sample submitted to MediaCodec when configuring via csd-0/1.
 */
internal class AvcPacket private constructor(
    val sample: ByteArray,
    val parameters: Parameters?,
    val idr: Boolean
) {
    class Parameters(val sps: ByteArray, val pps: ByteArray, val size: VideoSize) {
        fun sameAs(other: Parameters?) =
            other != null && sps.contentEquals(other.sps) && pps.contentEquals(other.pps)
    }

    companion object {
        fun parse(data: ByteArray): AvcPacket {
            var sps: ByteArray? = null
            var pps: ByteArray? = null
            var picture = 0
            var offset = 0
            var kept = 0
            var filtered: ByteArray? = null
            while (offset < data.size) {
                require(offset + 3 < data.size && data[offset] == 0.toByte() &&
                    data[offset + 1] == 0.toByte())
                val header = offset + if (data[offset + 2] == 1.toByte()) 3 else 4
                require(header < data.size && data[header - 1] == 1.toByte() &&
                    (header == offset + 3 || data[offset + 2] == 0.toByte()))
                val kind = data[header].toInt() and 31
                require(data[header] >= 0)
                val end = nextStart(data, header + 1)
                require(end > header + 1)
                if (kind == 7 || kind == 8) {
                    require(picture == 0 && end - header <= 4096)
                    val csd = ByteArray(4 + end - header)
                    csd[3] = 1
                    data.copyInto(csd, 4, header, end)
                    if (kind == 7) {
                        require(sps == null)
                        sps = csd
                    } else {
                        require(sps != null && pps == null)
                        pps = csd
                    }
                    if (filtered == null) {
                        filtered = ByteArray(data.size)
                        data.copyInto(filtered, 0, 0, offset)
                    }
                } else {
                    if (kind == 1 || kind == 5) {
                        require(picture == 0 || picture == kind)
                        picture = kind
                    }
                    filtered?.let { data.copyInto(it, kept, offset, end) }
                    kept += end - offset
                }
                offset = end
            }
            require(picture != 0)
            val params = sps?.let { Parameters(it, requireNotNull(pps), dimensions(it)) }
            return AvcPacket(filtered?.copyOf(kept) ?: data, params, picture == 5)
        }

        private fun nextStart(data: ByteArray, from: Int): Int {
            var i = from
            while (i + 2 < data.size) {
                if (data[i] == 0.toByte() && data[i + 1] == 0.toByte() && data[i + 2] == 1.toByte()) {
                    return if (i > from && data[i - 1] == 0.toByte()) i - 1 else i
                }
                i++
            }
            return data.size
        }

        // H.264 7.3.2.1.1. The Windows encoders produce 8-bit 4:2:0.
        private fun dimensions(sps: ByteArray): VideoSize {
            val bits = Bits(sps)
            val profile = bits.read(8)
            bits.read(16) // constraint flags and level
            require(bits.ue() <= 31)
            when (profile) {
                66, 77, 88 -> Unit
                100, 110, 122, 244 -> {
                    require(bits.ue() == 1 && bits.ue() == 0 && bits.ue() == 0)
                    bits.read(1)
                    if (bits.read(1) == 1) {
                        repeat(8) { list ->
                            if (bits.read(1) == 1) {
                                var scale = 8
                                repeat(if (list < 6) 16 else 64) {
                                    if (scale != 0) scale = (scale + bits.se()) and 255
                                }
                            }
                        }
                    }
                }
                else -> throw IllegalArgumentException("Unsupported AVC profile")
            }
            require(bits.ue() <= 12)
            when (bits.ue()) {
                0 -> require(bits.ue() <= 12)
                1 -> {
                    bits.read(1)
                    bits.se()
                    bits.se()
                    repeat(bits.ue().also { require(it <= 255) }) { bits.se() }
                }
                2 -> Unit
                else -> throw IllegalArgumentException("Invalid picture order")
            }
            require(bits.ue() <= 16)
            bits.read(1)
            val codedWidth = (bits.ue() + 1) * 16
            val mapHeight = (bits.ue() + 1) * 16
            val fieldFactor = 2 - bits.read(1)
            val codedHeight = mapHeight * fieldFactor
            require(maxOf(codedWidth, codedHeight) <= 2560 && minOf(codedWidth, codedHeight) <= 1440)
            if (fieldFactor == 2) bits.read(1)
            bits.read(1)
            if (bits.read(1) == 0) return VideoSize(codedWidth, codedHeight)
            return VideoSize(
                codedWidth - 2 * (bits.ue() + bits.ue()),
                codedHeight - 2 * fieldFactor * (bits.ue() + bits.ue())
            )
        }
    }

    /** Remove emulation-prevention bytes and bound all Exp-Golomb fields before arithmetic. */
    private class Bits(sps: ByteArray) {
        private val rbsp = ByteArray(sps.size)
        private var length = 0
        private var cursor = 0

        init {
            var zeros = 0
            for (i in 5 until sps.size) {
                val value = sps[i]
                if (zeros == 2 && value == 3.toByte()) {
                    zeros = 0
                    continue
                }
                rbsp[length++] = value
                zeros = if (value == 0.toByte()) zeros + 1 else 0
            }
        }

        fun read(count: Int): Int {
            require(cursor + count <= length * 8)
            var result = 0
            repeat(count) {
                val byte = rbsp[cursor / 8].toInt()
                result = result * 2 + ((byte shr (7 - cursor % 8)) and 1)
                cursor++
            }
            return result
        }

        fun ue(): Int {
            var zeros = 0
            while (read(1) == 0) require(++zeros <= 20)
            return (1 shl zeros) - 1 + read(zeros)
        }

        fun se(): Int {
            val n = ue()
            return if (n % 2 == 0) -(n / 2) else (n + 1) / 2
        }
    }
}
