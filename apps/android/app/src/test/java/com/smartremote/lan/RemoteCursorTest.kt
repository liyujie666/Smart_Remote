package com.smartremote.lan

import org.junit.Assert.*
import org.junit.Test

class RemoteCursorTest {
    private val active = LanState(phase = Phase.Viewing, control = true, ready = true,
        width = 1280, height = 720, epoch = 42)

    @Test fun shapeIdsMatchWireAndUnrecognizedShapesFallBackToArrow() {
        assertEquals(RemoteCursor.Arrow, active.cursorShape)
        val text = active.withCursorShape(1)
        assertEquals(RemoteCursor.Text, text.cursorShape)
        assertEquals(active.copy(cursorShape = RemoteCursor.Text), text)
        assertTrue(text.acceptsInput(active.epoch))
        assertSame(text, text.withCursorShape(1))
        assertEquals(RemoteCursor.Hand, text.withCursorShape(2).cursorShape)
        assertEquals(active, text.withCursorShape(0))
        assertEquals(active, text.withCursorShape(255))
        assertEquals((0..10).toList(), RemoteCursor.entries.map { it.id })
    }

    @Test fun shapeChangesKeepAnActiveDragAndItsLocalPosition() {
        var state = active
        val surface = DesktopSurface()
        val events = mutableListOf<Triple<Int, Int, Int>>()
        val input = RemoteInput({ epoch, action, _, x, y, _ ->
            if (state.acceptsInput(epoch)) events.add(Triple(action, x, y))
        }, state.epoch, state.canOperate, surface)
        val start = surface.cursor
        val end = Point(.7f, .4f)
        assertTrue(input.down(1))
        state = state.withCursorShape(1)
        input.move(end)
        state = state.withCursorShape(0)
        assertEquals(end, surface.cursor)
        assertEquals(1, input.held)
        input.up(1)
        assertEquals(listOf(Triple(2, start.wireX, start.wireY),
            Triple(1, end.wireX, end.wireY), Triple(3, end.wireX, end.wireY)), events)
    }

    @Test fun lockClearsShapeAndViewOnlyIgnoresHints() {
        val locked = active.withCursorShape(1).withDesktopLock(1)
        for (state in listOf(locked, active.copy(control = false), active.copy(phase = Phase.Waiting))) {
            assertSame(state, state.withCursorShape(2))
            assertEquals(RemoteCursor.Arrow, state.cursorShape)
        }
        assertEquals(RemoteCursor.Arrow, locked.withDesktopLock(0).cursorShape)
    }
}
