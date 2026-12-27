package com.smartremote.lan

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test

class VideoPacketTest {
    // SPS/PPS from libx264 -tune zerolatency using a solid color source.
    private val baseline = "000000016742C01FDA014016EC0440000003004000000CA3C60CA80000000168CE0FC8"
    private val high = "0000000167640028ACB200F0044FCB80880000030008000003019478C192400000000168EBC3CB22C0"
    private val idr = "000001658884"
    private fun hex(value: String) = value.chunked(2).map { it.toInt(16).toByte() }.toByteArray()

    @Test fun dimensionsAccountForSpsCropAndPortrait() {
        for ((sets, expected) in listOf(
            baseline to VideoSize(1280, 720),
            high to VideoSize(1920, 1080),
            "0000000167640028ACB20088078F2F80880000030008000003019478C192400000000168EBC3CB22C0" to VideoSize(1080, 1920),
            "000000016742C032DA00A002D6C044000003000400000300CA3C60CA800000000168CE0FC8" to VideoSize(2560, 1440),
            "0000000167640020ACB602B030F37808800000030080000019478C19700000000168EAC3CB22C0" to VideoSize(1366, 768)
        )) {
            val frame = AvcPacket.parse(hex(sets + idr))
            assertTrue(frame.idr)
            assertEquals(expected, frame.parameters!!.size)
            assertArrayEquals(hex(idr), frame.sample)
        }
    }

    @Test fun csdIsNormalizedAndOnlyRemovedFromMediaSample() {
        val aud = "0000000109F0"
        val sei = "0000010605FF80000003000180"
        val slices = idr + "00000001658988"
        val shortCodes = baseline.replace("00000001", "000001")
        val frame = AvcPacket.parse(hex(aud + shortCodes + sei + slices))
        val same = AvcPacket.parse(hex(baseline + idr))
        assertArrayEquals(hex(aud + sei + slices), frame.sample)
        assertArrayEquals(hex(baseline), frame.parameters!!.sps + frame.parameters.pps)
        assertTrue(frame.parameters.sameAs(same.parameters))
        assertFalse(frame.parameters.sameAs(AvcPacket.parse(hex(high + idr)).parameters))
    }

    @Test fun predictedAccessUnitUsesPreviousConfig() {
        val sample = hex("0000000141ABCD00000141FEAB")
        val frame = AvcPacket.parse(sample)
        assertNull(frame.parameters)
        assertFalse(frame.idr)
        assertTrue(frame.sample === sample)
    }

    @Test fun malformedOrOversizedFramesFailBeforeAllocation() {
        val tooLarge = "0000000167640032ACB20050816BC47808800000030080000019478C19240000000168EBC3CB22C0"
        for (invalid in listOf("", "000001", "00000165", "00000004FFFE", baseline, "00000167DD" + idr,
            "00000167DD00000168AA" + idr, "00000168AA" + idr, idr + baseline,
            idr + "00000141AA", tooLarge + idr, "000001E5AA",
            "0000016742002800000003000000000168AA" + idr)) {
            assertThrows(invalid, IllegalArgumentException::class.java) { AvcPacket.parse(hex(invalid)) }
        }
        assertThrows(IllegalArgumentException::class.java) { VideoSize(1500, 1500) }
        assertThrows(IllegalArgumentException::class.java) { VideoSize(0, 1440) }
    }
}
