package com.smartremote.lan

import org.junit.Assert.*
import org.junit.Test

class RemoteReturnTest {
    private val me = "a".repeat(64)
    private val host = "b".repeat(64)
    private val other = "c".repeat(64)
    private val viewing = LanState(phase = Phase.Viewing, control = true, muted = true)
    private val device = AccountDevice(host, "Office", true, false, true, "windows")
    private val login = AccountState(id = me, online = true, devices = listOf(device))

    @Test fun onlyAStartedSameAccountDesktopMayReturn() {
        for (phase in Phase.entries.filter { it != Phase.Viewing }) {
            assertNull(ReturnTarget.capture(viewing.copy(phase = phase), me, host))
        }
        for (id in listOf(null, "", me, "123456789")) {
            assertNull(ReturnTarget.capture(viewing, me, id))
        }
        assertNull(ReturnTarget.capture(viewing, "", host))
        assertEquals(ReturnTarget(me, host, false, true), ReturnTarget.capture(viewing, me, host))
    }

    @Test fun renewedGrantCannotSilentlyEnableInputAfterReadOnlyOrLocalPause() {
        for (previous in listOf(viewing.copy(control = false), viewing.copy(paused = true))) {
            val target = checkNotNull(ReturnTarget.capture(previous, me, host))
            assertTrue(target.viewOnly)
            assertTrue(target.muted)
            assertFalse(target.relayOnly)
        }
    }

    @Test fun bindBothIdentitiesAndWaitForTheOldBusyRecordToClear() {
        val target = ReturnTarget(me, host, false, false)
        val namesake = device.copy(id = other)
        assertNull(target.available(login.copy(id = other)))
        assertNull(target.available(login.copy(online = false)))
        assertNull(target.available(login.copy(busy = true)))
        assertNull(target.available(login.copy(devices = listOf(namesake))))
        for (old in listOf(device.copy(online = false), device.copy(busy = true), device.copy(canHost = false))) {
            assertNull(target.available(login.copy(devices = listOf(namesake, old))))
        }
        val renamed = device.copy(name = "Renamed")
        assertEquals(renamed, target.available(login.copy(devices = listOf(namesake, renamed))))
    }

    @Test fun recoverTransientLossUntilForegroundHeartbeatAndNeverRetryDenial() {
        val window = BackgroundWindow()
        window.hide(false)
        assertFalse(window.hubLost(true))
        assertFalse(window.recoverable(10))
        window.hide(true)
        assertTrue(window.hubLost(true))
        assertFalse(window.hubLost(false))
        for (reason in listOf(3, 5, 8, 9, 10, 12)) assertTrue(window.recoverable(reason))
        for (reason in listOf(0, 1, 2, 4, 6, 7, 11, 15)) assertFalse(window.recoverable(reason))
        window.clear()
        assertFalse(window.hubLost(true))
        assertFalse(window.recoverable(5))
    }
}
