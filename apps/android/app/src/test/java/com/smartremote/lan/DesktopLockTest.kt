package com.smartremote.lan

import org.junit.Assert.*
import org.junit.Test

class DesktopLockTest {
    private val active = LanState(phase = Phase.Viewing, ready = true, control = true, audio = true,
        width = 640, height = 360, textInput = true, epoch = 42)

    @Test fun oldControllersAndNonViewingPhasesKeepTheirOriginalState() {
        assertFalse(active.desktopLocked)
        assertTrue(active.canOperate)
        assertTrue(active.playSound(true))
        assertSame(active, active.withDesktopLock(0))
        assertSame(active, active.withDesktopLock(2))
        for (phase in Phase.entries.filter { it != Phase.Viewing }) {
            val other = active.copy(phase = phase)
            assertSame(other, other.withDesktopLock(1))
        }
    }

    @Test fun suppressInputAndSoundWithoutClosingTheSession() {
        val locked = active.withDesktopLock(1)
        assertEquals(Phase.Viewing, locked.phase)
        assertTrue(locked.desktopLocked)
        assertTrue(locked.control && locked.audio && locked.textInput)
        assertTrue(locked.inputPaused)
        assertFalse(locked.canOperate)
        assertFalse(locked.playSound(true))
        assertSame(locked, locked.withDesktopLock(1))
        assertFalse(locked.copy(ready = false).copy(ready = true).canOperate)
        assertEquals(ConnectionStatus.Locked, ConnectionStatus.current(locked.phase, false, false, false, true))
        assertEquals(ConnectionStatus.Viewing, ConnectionStatus.current(locked.phase, false, false, false))
    }

    @Test fun rapidLockUnlockRejectsOldTouchAndEditorCallbacks() {
        val locked = active.withDesktopLock(1)
        val resumed = locked.withDesktopLock(0)
        assertTrue(active.acceptsInput(active.epoch))
        assertFalse(locked.acceptsInput(active.epoch))
        assertFalse(locked.acceptsInput(locked.epoch))
        assertFalse(resumed.acceptsInput(active.epoch))
        assertFalse(resumed.acceptsInput(locked.epoch))
        assertTrue(resumed.acceptsInput(resumed.epoch))
        assertNotEquals(active.lockGeneration, resumed.lockGeneration)
        assertTrue(resumed.playSound(true))
        assertFalse(resumed.playSound(false))
    }

    @Test fun unlockDoesNotGrantControlOrUnmuteLocalChoices() {
        for (previous in listOf(active.copy(control = false), active.copy(paused = true),
                active.copy(ready = false), active.copy(width = 0))) {
            val resumed = previous.withDesktopLock(1).withDesktopLock(0)
            assertFalse(resumed.canOperate)
            assertEquals(previous.inputPaused, resumed.inputPaused)
            assertEquals(previous.viewOnly, resumed.viewOnly)
        }
        for (previous in listOf(active.copy(audio = false), active.copy(muted = true))) {
            assertFalse(previous.withDesktopLock(1).withDesktopLock(0).playSound(true))
        }
    }
}
