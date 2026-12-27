package com.smartremote.lan

import androidx.compose.ui.geometry.Offset
import org.junit.Assert.*
import org.junit.Test

class TouchMotionTest {
    private val events = mutableListOf<Pair<Int, Int>>()
    private val surface = DesktopSurface()
    private val input = RemoteInput({ _, action, key, _, _, _ -> events.add(action to key) }, 1, true, surface)

    private fun stroke(area: MouseArea) = MouseStroke(input, area, 1000, 500, 4f, 14f)

    @Test fun floatingMouseMovementNeverPressesEvenWhenReturningToOrigin() {
        for (area in MouseArea.entries) {
            val stroke = stroke(area)
            stroke.move(Offset(2f, 0f), 20)
            stroke.move(Offset(6f, -3f), 50)
            assertEquals(.508f, surface.cursor.x, .00001f)
            stroke.move(Offset(-8f, 3f), 80)
            stroke.release(area, 100) { fail("Drag folded the mouse") }
            assertEquals(.5f, surface.cursor.x, .00001f)
        }
        assertEquals(MouseArea.entries.size * 2, events.size)
        assertTrue(events.all { it.first == 1 })
    }

    @Test fun floatingMouseRequiresShortReleaseInOriginalKey() {
        stroke(MouseArea.Left).release(MouseArea.Right, 50) { fail() }
        stroke(MouseArea.Right).release(MouseArea.Right, 450) { fail() }
        stroke(MouseArea.Body).release(MouseArea.Body, 80) { fail() }
        stroke(MouseArea.Left).also {
            it.move(Offset(10f, 1f), 700)
            it.release(MouseArea.Left, 800) { fail() }
        }
        stroke(MouseArea.Left).release(MouseArea.Left, 83) { fail() }
        stroke(MouseArea.Right).release(MouseArea.Right, 65) { fail() }
        assertEquals(listOf(1 to 0, 2 to 1, 3 to 1, 2 to 2, 3 to 2), events)
    }

    @Test fun floatingWheelRemainsWheelAndDoesNotMoveCursor() {
        val stroke = stroke(MouseArea.Wheel)
        stroke.move(Offset(2f, 16f), 20)
        stroke.move(Offset(36f, 4f), 110)
        stroke.release(MouseArea.Wheel, 130) { fail() }
        assertEquals(Point(), surface.cursor)
        assertEquals(listOf(4 to 0), events)
    }

    @Test fun onlySteadyHoldThenMotionCanStartSelection() {
        fun gate() = StrokeGate(6f, 500)
        val quick = gate()
        quick.update(Offset(20f, 0f), 70)
        quick.update(Offset.Zero, 670)
        assertFalse(quick.heldBeforeMove)
        assertFalse(quick.tap(80))
        assertEquals(0, quick.directClick(670))
        val slow = gate()
        slow.update(Offset(5f, 0f), 390)
        slow.update(Offset(8f, 0f), 530)
        assertFalse(slow.heldBeforeMove)
        val hold = gate()
        hold.update(Offset(1f, 1f), 180)
        assertEquals(1, hold.directClick(180))
        assertEquals(0, hold.directClick(400))
        assertEquals(2, hold.directClick(540))
        hold.update(Offset(8f, 0f), 600)
        assertTrue(hold.heldBeforeMove)
        assertEquals(0, hold.directClick(750))
    }

    @Test fun twoFingersSeparateTapJitterPinchAndScroll() {
        val a = Offset(80f, 100f)
        val b = Offset(170f, 100f)
        val pair = FingerPair(a, b, 8f, 30)
        assertFalse(FingerPair(a, b, 8f, 300).canTap)
        repeat(16) {
            val shift = Offset(1f, if (it % 2 == 0) 2f else -2f)
            pair.update(a + shift, b + shift)
            assertTrue(pair.canTap)
            assertEquals(1f, pair.zoom, 0f)
            assertEquals(Offset.Zero, pair.pan)
            assertEquals(0f, pair.scroll, 0f)
        }
        val pinch = Offset(20f, -15f)
        pair.update(a - pinch, b + pinch)
        assertTrue(pair.zoom > 1f)
        assertEquals(0f, pair.scroll, 0f)
        pair.update(a, b)
        assertFalse(pair.canTap)
        val scroll = FingerPair(a, b, 8f, 65)
        val dy = Offset(0f, 24f)
        scroll.update(a + dy, b)
        assertEquals(0f, scroll.scroll, 0f)
        scroll.update(a + dy, b + dy)
        assertEquals(24f, scroll.scroll, 0f)
        assertFalse(scroll.canTap)
    }

    @Test fun longPressDragsAtTheExistingPointerAndReleasesOnce() {
        for (mode in listOf(Mode.Pointer, Mode.Pad)) {
            events.clear()
            surface.cursor = Point(.3f, .7f)
            val stroke = StrokeGate(6f, 500)
            stroke.update(Offset(1f, -1f), 400)
            assertFalse(stroke.beginDrag(input, mode, Point()))
            stroke.update(Offset(12f, 2f), 510)
            assertTrue(stroke.beginDrag(input, mode, Point()))
            assertEquals(Point(.3f, .7f), surface.cursor)
            assertEquals(1, input.held)
            input.relative(.12f, -.1f)
            assertEquals(.42f, surface.cursor.x, .00001f)
            assertEquals(.60f, surface.cursor.y, .00001f)
            input.up(1)
            input.up(1)
            assertEquals(0, input.held)
            assertFalse(stroke.tap(580))
            assertEquals(listOf(2 to 1, 1 to 0, 3 to 1), events)
        }
    }

    @Test fun swipePanAndSeparateButtonDoNotAcquireAnotherLeftPress() {
        val swipe = StrokeGate(6f, 500)
        swipe.update(Offset(10f, 0f), 100)
        swipe.update(Offset(20f, 0f), 700)
        assertFalse(swipe.beginDrag(input, Mode.Pointer, Point()))
        val held = StrokeGate(6f, 500)
        held.update(Offset(10f, 0f), 550)
        assertFalse(held.beginDrag(input, Mode.Pan, Point()))
        assertTrue(input.down(2))
        assertFalse(held.beginDrag(input, Mode.Pointer, Point()))
        assertEquals(2, input.held)
        input.up(2)
        val origin = Point(.2f, .4f)
        assertTrue(held.beginDrag(input, Mode.Direct, origin))
        assertEquals(origin, surface.cursor)
        input.up(1)
        assertEquals(listOf(2 to 2, 3 to 2, 1 to 0, 2 to 1, 3 to 1), events)
    }

    @Test fun verticalSwipesSendWheelStepsWithoutZoomOrPanEvenWhenSpacingDrifts() {
        val a = Offset(80f, 100f)
        val b = Offset(170f, 100f)
        for (mode in listOf(Mode.Pointer, Mode.Pad)) {
            val steps = mutableListOf<Int>()
            val sink = RemoteInput({ _, action, _, x, y, value ->
                assertEquals(4, action)
                assertEquals(Point().wireX, x)
                assertEquals(Point().wireY, y)
                steps.add(value)
            }, 1, true, surface)
            val wheel = Scroll(sink, 20f)
            val pair = FingerPair(a, b, 8f, 35, mode)
            fun slide(y: Float, drift: Float) {
                pair.update(a + Offset(0f, y), b + Offset(drift, y))
                assertEquals(Offset.Zero, pair.pan)
                assertEquals(1f, pair.zoom, 0f)
                wheel.add(pair.scroll)
            }
            slide(7f, 0f)
            slide(12f, 2f)
            slide(20f, 14f)
            slide(-20f, 20f)
            assertEquals(listOf(-120, 240), steps)
            assertFalse(pair.canTap)
        }
    }

    @Test fun pinchHorizontalPanAndViewOnlyNeverBecomeWheelInput() {
        val a = Offset(80f, 100f)
        val b = Offset(170f, 100f)
        val horizontal = Offset(20f, 0f)
        val vertical = Offset(0f, -40f)
        val pinch = FingerPair(a, b, 8f, 25, Mode.Pointer)
        pinch.update(a - horizontal, b + horizontal)
        assertTrue(pinch.zoom > 1f)
        pinch.update(a + vertical, b + vertical)
        assertEquals(0f, pinch.scroll, 0f)
        val pan = FingerPair(a, b, 8f, 25, Mode.Pointer)
        pan.update(a + horizontal, b + horizontal)
        assertEquals(horizontal, pan.pan)
        pan.update(a + vertical, b + vertical)
        assertEquals(0f, pan.scroll, 0f)
        for (mode in listOf(Mode.Pan, Mode.Direct)) {
            val pair = FingerPair(a, b, 8f, 25, mode)
            pair.update(a + vertical, b + vertical)
            assertEquals(0f, pair.scroll, 0f)
            assertEquals(vertical, pair.pan)
        }
    }

    @Test fun explicitPressOwnsReleaseAndZoomKeepsCursorReachable() {
        assertTrue(input.down(1))
        input.click(1)
        input.click(2)
        input.up(2)
        input.relative(.15f, .1f)
        input.up(1)
        assertEquals(listOf(2 to 1, 1 to 0, 3 to 1), events)
        surface.view = Viewport(2f, 0f, 0f)
        assertEquals(Point(1f, 1f), surface.view.screen(surface.cursor))
        input.relative(1f, 1f)
        assertEquals(Point(1f, 1f), surface.cursor)
        assertEquals(Point(1f, 1f), surface.view.screen(surface.cursor))
    }

    @Test fun aSecondSurfaceCancelsClicksUntilTheFirstReleases() {
        assertTrue(input.claimSurface())
        assertFalse(input.claimSurface())
        assertTrue(input.interrupted)
        assertFalse(input.claimSurface())
        input.leaveSurface()
        assertTrue(input.claimSurface())
        assertFalse(input.interrupted)
        input.leaveSurface()
    }
}
