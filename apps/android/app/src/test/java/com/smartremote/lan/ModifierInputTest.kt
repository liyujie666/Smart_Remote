package com.smartremote.lan

import org.junit.Assert.*
import org.junit.Test

class ModifierInputTest {
    private val events = mutableListOf<String>()
    private val modifiers = InputModifiers()
    private fun receiver() = RemoteInput({ _, action, code, _, _, value ->
        events.add(if (action == 4) "wheel:$value" else "$action:$code")
    }, 7L, true, DesktopSurface(), modifiers) { _, value -> events.add("text:$value") }

    private fun RemoteInput.lock(vk: Int) {
        tapAt(vk, 0)
        tapAt(vk, 100)
        assertTrue(locked(vk))
    }

    @Test fun ctrlLockSurvivesSeveralClicksAndSaveUntilExplicitRelease() {
        val input = receiver()
        input.lock(Ctrl)
        input.click(1)
        input.move(Point(.1f, .3f))
        input.click(1)
        input.chord(ToolAction.Save.keys)
        assertTrue(input.locked(Ctrl))
        input.keyTap(Ctrl)
        assertFalse(input.active(Ctrl))
        assertEquals(listOf("5:17", "2:1", "3:1", "1:0", "2:1", "3:1", "5:83", "6:83", "6:17"), events)
    }

    @Test fun singleTapReleasesOnlyAfterDragAndKeyComboEnds() {
        val input = receiver()
        input.keyTap(Shift)
        input.down(1)
        input.relative(.1f, .1f)
        input.up(1)
        input.keyTap(Alt)
        input.keyTap(9)
        assertEquals(listOf("5:16", "2:1", "1:0", "3:1", "6:16", "5:18", "5:9", "6:9", "6:18"), events)
    }

    @Test fun transferringToKeyboardDoesNotRepressOrStrandModifiers() {
        val old = receiver()
        old.lock(Win)
        old.keyTap(Shift)
        old.endTool(keepModifiers = true)
        val next = receiver()
        old.keyTap(Win)
        assertFalse(old.commit("过期输入"))
        next.keyTap(83)
        next.endTool()
        next.endTool()
        assertEquals(listOf("5:91", "5:16", "5:83", "6:83", "6:16", "6:91"), events)
    }

    @Test fun wheelPulsesRespectCtrlAndTextReleasesHeldKeysBeforeCommit() {
        val input = receiver()
        input.wheelDelta(-40)
        input.keyTap(Ctrl)
        input.wheelDelta(120)
        assertFalse(input.active(Ctrl))
        input.lock(Ctrl)
        input.wheelDelta(-120)
        assertTrue(input.commit("已完成"))
        assertFalse(input.locked(Ctrl))
        assertEquals(listOf("wheel:-40", "5:17", "wheel:120", "6:17", "5:17", "wheel:-120",
            "6:17", "text:已完成"), events)
    }

    @Test fun slowSecondTapCancelsPendingAndCloseReleasesMouseBeforeLockedKey() {
        val input = receiver()
        input.tapAt(Ctrl, 20)
        input.tapAt(Ctrl, 620)
        assertFalse(input.active(Ctrl))
        input.lock(Shift)
        input.down(2)
        input.endTool()
        input.up(2)
        assertEquals(listOf("5:16", "2:2", "3:2", "6:16"), events)
    }
}
