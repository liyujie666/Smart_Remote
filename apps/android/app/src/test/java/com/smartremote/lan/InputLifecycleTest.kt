package com.smartremote.lan

import org.junit.Assert.*
import org.junit.Test

class InputLifecycleTest {
    private val events = mutableListOf<List<Int>>()

    private fun sink(enabled: Boolean = true, epoch: Long = 17) = RemoteInput(
        { id, action, code, x, y, value -> events.add(listOf(id.toInt(), action, code, x, y, value)) },
        epoch, enabled, DesktopSurface()
    )

    @Test fun lateImeAndPointerCannotReachNewControls() {
        val old = sink()
        old.down(1)
        old.retire() // Native release is owned by the model.
        val current = sink(epoch = 18)
        old.up(1)
        old.move(Point(0f, 1f))
        old.click(2)
        old.wheel(-1)
        old.chord(listOf(Shift, 65))
        current.click(2)
        assertEquals(listOf(17, 18, 18), events.map { it[0] })
        assertEquals(listOf(2, 2, 3), events.map { it[1] })
    }

    @Test fun unicodeLineIsOneOperationWithoutRemoteKeystrokes() {
        val lines = mutableListOf<Pair<Long, String>>()
        val input = RemoteInput({ _, _, _, _, _, _ -> fail("No virtual keys for text") },
            18, true, DesktopSurface()) { id, line -> lines.add(id to line) }
        val mixed = " abC 中文 👩‍💻 "
        assertTrue(input.commit(mixed))
        for (bad in listOf("", "\uD800", "a\uDC00", "a\nb", "a\tb", "a\u0000b", "\u2028", "a".repeat(1025)))
            assertFalse(input.commit(bad))
        assertTrue(input.commit("字".repeat(1024)))
        input.retire()
        assertFalse(input.commit("late"))
        assertFalse(sink().commit("old host"))
        assertEquals(listOf(18L to mixed, 18L to "字".repeat(1024)), lines)
    }

    @Test fun computerKeyboardHasTheSamePhysicalKeysInBothOrientations() {
        val wide = computerRows(false).flatten().map { it.vk }.sorted()
        val narrow = computerRows(true).flatten().map { it.vk }.sorted()
        assertEquals(wide, narrow)
        assertTrue(wide.all { it in 8..254 })
        assertTrue(wide.containsAll((112..123).toList()))
        assertTrue(wide.containsAll(listOf(8, 9, 13, 27, Shift, Ctrl, Alt, Win, 33, 34, 35, 36,
            37, 38, 39, 40, 45, 46)))
    }

    @Test fun readOnlyAndDisabledStatesHaveNoInputs() {
        val granted = LanState(phase = Phase.Viewing, control = true, ready = true, width = 640, height = 480)
        assertTrue(granted.canOperate)
        for (state in listOf(granted.copy(control = false), granted.copy(ready = false),
            granted.copy(paused = true), granted.copy(phase = Phase.Closing),
            granted.copy(blocked = true), granted.copy(width = 0))) {
            val blocked = sink(state.canOperate)
            blocked.click(1)
            blocked.chord(listOf(Ctrl, 67))
            blocked.wheel(1)
        }
        assertTrue(events.isEmpty())
    }

    @Test fun combinationsReleaseInReverseOrderAndWheelUsesCursor() {
        val input = sink()
        input.chord(listOf(Win, 68))
        assertEquals(listOf(5, 5, 6, 6), events.map { it[1] })
        assertEquals(listOf(Win, 68, 68, Win), events.map { it[2] })
        assertEquals(listOf(1, 0, 0, 1), events.map { it[5] })
        input.move(Point(1f, 0f))
        input.wheel(-1)
        assertEquals(listOf(17, 4, 0, 65535, 0, -120), events.last())
    }
}
