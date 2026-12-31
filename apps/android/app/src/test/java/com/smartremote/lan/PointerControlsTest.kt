package com.smartremote.lan

import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Rect
import androidx.compose.ui.geometry.Size
import org.junit.Assert.*
import org.junit.Test

class PointerControlsTest {
    @Test fun movementStartsBeforeReleaseAndCenterClearsPendingRepeat() {
        val slider = PointerSlider(50f, 3f, false)
        assertEquals(0, slider.update(2.9f, 0))
        assertEquals(-120, slider.update(3f, 20))
        assertEquals(0, slider.update(4f, 40))
        assertEquals(120, slider.update(-70f, 60))
        assertEquals(-1f, slider.fraction, 0f)
        for (time in 80L..120L step 20) assertEquals(0, slider.update(-70f, time))
        // Returning to centre takes precedence over the next repeat.
        assertEquals(0, slider.update(0f, 200))
        assertEquals(0, slider.update(1f, 5_000))
        assertEquals(0f, slider.fraction, 0f)
        assertEquals(-120, slider.update(6f, 5_020))
    }

    @Test fun offsetSetsRateAndAnEndpointDoesNotLatch() {
        fun moved(distance: Float): Int {
            val slider = PointerSlider(50f, 3f, false)
            return (0L..2_000L step 20).sumOf { slider.update(-distance, it) }
        }
        assertTrue(moved(4f) < moved(25f))
        assertTrue(moved(25f) < moved(50f))
        assertEquals(moved(50f), moved(500f))
        // One full detent, then five detents/s (allow one rounding boundary).
        assertTrue(moved(50f) in 1280..1320)
        val slider = PointerSlider(50f, 3f, false)
        assertEquals(120, slider.update(-50f, 0))
        for (time in 20L..400L step 20) assertEquals(0, slider.update(-4f, time))
        assertEquals(-120, slider.update(4f, 620))
    }

    @Test fun sustainedScrollDoublesAtEveryOffsetWithoutChangingTheInitialDetent() {
        for (distance in listOf(5f, 25f, 50f, -50f)) {
            val slider = PointerSlider(50f, 3f, false)
            val direction = if (distance < 0) 1 else -1
            assertEquals(120 * direction, slider.update(distance, 0))
            val units = (1L..1250L).sumOf { slider.update(distance, it * 32L) }
            val oldRate = 1.5 * (.55 + 4.45 * Math.pow(kotlin.math.abs(distance.toDouble()) / 50, 1.45))
            assertEquals(oldRate * 2 * 40, units / (40.0 * direction), 1.0)
        }
    }

    @Test fun zoomUsesWholeDetentsAndAFrozenUiDoesNotBurstOnResume() {
        val slider = PointerSlider(50f, 3f, true)
        assertEquals(120, slider.update(-50f, 0))
        assertEquals(0, slider.update(-50f, 5_000))
        assertEquals(-120, slider.update(50f, 5_020))
        val held = (1L..50L).map { slider.update(50f, 5_020 + 20 * it) }
        assertEquals(listOf(-120, -120), held.filter { it != 0 })
    }

    @Test fun leftButtonAlwaysDragsExceptWhileArrangingControls() {
        val left = PointerPress(PointerControl.Left, 4f)
        assertEquals(PointerPress.Mode.Drag, left.mode)
        assertEquals(PointerPress.Mode.Drag, left.update(Offset.Zero, 750))
        assertEquals(PointerPress.Mode.Drag, left.update(Offset(80f, 120f), 1_500))
        for (control in PointerControl.entries) {
            val edit = PointerPress(control, 4f, editing = true)
            assertEquals(PointerPress.Mode.Reposition, edit.update(Offset(0f, 30f), 30))
        }
    }

    @Test fun rightAndWheelRetainHoldToRepositionAndNeverSwitchMidGesture() {
        for (control in listOf(PointerControl.Right, PointerControl.Wheel)) {
            val hold = PointerPress(control, 4f)
            assertEquals(PointerPress.Mode.Waiting, hold.update(Offset(1f, 2f), 449))
            assertEquals(PointerPress.Mode.Reposition, hold.update(Offset.Zero, 450))
            assertEquals(PointerPress.Mode.Reposition, hold.update(Offset(80f, 120f), 600))
            val drag = PointerPress(control, 4f)
            val expected = if (control == PointerControl.Wheel) PointerPress.Mode.Scroll else PointerPress.Mode.Drag
            assertEquals(expected, drag.update(Offset(0f, 5f), 15))
            assertEquals(expected, drag.update(Offset.Zero, 620))
        }
        val sideways = PointerPress(PointerControl.Wheel, 4f)
        assertEquals(PointerPress.Mode.Cancel, sideways.update(Offset(12f, 1f), 100))
    }

    @Test fun leftDragStartsAtCursorAndOnlyTheActiveFingerMovesIt() {
        val events = mutableListOf<Pair<Int, Point>>()
        val surface = DesktopSurface()
        val input = RemoteInput({ _, action, _, _, _, _ -> events.add(action to surface.cursor) }, 1, true, surface)
        val drag = PointerDrag(input, Size(1000f, 500f), 3f)
        assertTrue(drag.start())
        assertEquals(1, input.held)
        drag.move(Offset(2f, 0f), Offset(2f, 0f), button = true)
        drag.move(Offset(70f, 0f), Offset(68f, 0f), button = true)
        drag.trackOnDesktop()
        drag.move(Offset(0f, 200f), Offset(0f, 200f), button = true)
        drag.move(Offset(0f, -25f), Offset(0f, -25f), button = false)
        drag.trackOnDesktop()
        drag.move(Offset(0f, 1f), Offset(0f, 1f), button = false)
        drag.move(Offset(0f, 25f), Offset(0f, 24f), button = false)
        drag.finish()
        drag.move(Offset(90f, 0f), Offset(20f, 0f), button = false)
        drag.finish()
        assertNull(input.pointerDrag)
        assertEquals(0, input.held)
        assertEquals(listOf(2 to Point(), 1 to Point(.57f, .5f), 1 to Point(.57f, .45f),
            1 to Point(.57f, .5f), 3 to Point(.57f, .5f)), events)
    }

    @Test fun interruptedOrRetiredDragCannotSendLateEvents() {
        val events = mutableListOf<Int>()
        val input = RemoteInput({ _, action, _, _, _, _ -> events.add(action) }, 1, true, DesktopSurface())
        val drag = PointerDrag(input, Size(500f, 500f), 3f)
        assertTrue(input.claimSurface())
        assertTrue(drag.start())
        assertFalse(input.claimSurface())
        drag.move(Offset(50f, 40f), Offset(50f, 40f), button = true)
        drag.finish()
        input.leaveSurface()
        assertTrue(input.claimSurface())
        assertTrue(drag.start())
        input.endTool()
        drag.finish()
        assertFalse(drag.start())
        assertEquals(listOf(2, 3, 2, 3), events)
    }

    @Test fun savedCentersScaleAndNeverOverlapOtherControlsOrRails() {
        val normal = PointerLayout(Size(760f, 350f), Rect(60f, 5f, 690f, 335f),
            50f, Size(40f, 144f), 6f)
        val wheel = PointerControl.Wheel
        val moved = normal.clamp(wheel, Offset(1000f, -30f))
        assertEquals(Offset(670f, 77f), moved)
        val saved = mapOf(wheel to normal.normalized(moved))
        val restored = normal.restore(saved)
        assertEquals(moved.x, restored.getValue(wheel).x, .01f)
        assertEquals(moved.y, restored.getValue(wheel).y, .01f)
        assertFalse(normal.clear(PointerControl.Left, moved, restored))

        val narrow = PointerLayout(Size(120f, 240f), Rect(5f, 5f, 115f, 235f),
            36f, Size(30f, 100f), 2f)
        val conflict = PointerControl.entries.associateWith { Offset(.5f, .5f) }
        for (layout in listOf(normal, narrow)) {
            for (map in listOf(emptyMap(), saved, conflict, mapOf(wheel to Offset(Float.NaN, -1f)))) {
                val positions = layout.restore(map)
                for ((key, center) in positions) {
                    assertEquals(center, layout.clamp(key, center))
                    assertTrue(layout.clear(key, center, positions))
                }
            }
        }
    }
}
