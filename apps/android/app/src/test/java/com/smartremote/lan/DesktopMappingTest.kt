package com.smartremote.lan

import org.junit.Assert.*
import org.junit.Test

class DesktopMappingTest {
    @Test fun fittedCornersAndOutside() {
        val fit = Viewport()
        for (x in listOf(0f, 1f)) for (y in listOf(0f, 1f)) {
            val hit = fit.desktop(x, y)!!
            assertEquals((x * 65535).toInt(), hit.wireX)
            assertEquals((y * 65535).toInt(), hit.wireY)
        }
        for (bad in listOf(-.001f, 1.001f, Float.NaN, Float.POSITIVE_INFINITY)) {
            assertNull(fit.desktop(bad, .5f))
            assertNull(fit.desktop(.5f, bad))
        }
    }

    @Test fun pinchPreservesPivotAndPanReachesAllFourEdges() {
        val focus = Point(.41f, .18f)
        val zoom = Viewport().adjust(4f, pivot = focus)
        assertEquals(3f, zoom.scale, 0f)
        assertEquals(focus.wireX, zoom.desktop(focus.x, focus.y)!!.wireX)
        assertEquals(focus.wireY, zoom.desktop(focus.x, focus.y)!!.wireY)
        for (x in listOf(0f, 1f)) for (y in listOf(0f, 1f)) {
            val pan = zoom.adjust(3f, dx = 5f - 10f * x, dy = 5f - 10f * y)
            assertEquals(Point(x, y), pan.desktop(x, y))
            assertEquals(Point(x, y), zoom.reveal(Point(x, y)).desktop(x, y))
            assertEquals(Viewport(), pan.adjust(.1f))
        }
    }

    @Test fun relativeMovementKeepsFractionsAndClamps() {
        var p = Point(0f, 0f)
        repeat(100) { p = p.moved(.000001f, .0000005f) }
        assertEquals(7, p.wireX)
        assertEquals(3, p.wireY)
        assertEquals(Point(0f, 1f), p.moved(-4f, 4f))
    }

    @Test fun keyboardFollowsCursorThroughZoomAndRestoresOriginalView() {
        for (scale in listOf(1f, 1.5f, 3f)) {
            val base = Viewport().adjust(scale)
            for (visible in listOf(.1f, .42f, .5f, .98f)) {
                for (i in 0..100) {
                    val p = Point(.5f, i / 100f)
                    val frame = base.aboveKeyboard(p, visible)
                    assertEquals(base.left, frame.left, 0f)
                    assertEquals(base.scale, frame.scale, 0f)
                    assertTrue(frame.screen(p).y in -.00001f..(visible + .00001f))
                    assertEquals(base, base.aboveKeyboard(p, 1f))
                }
            }
        }
    }
}
