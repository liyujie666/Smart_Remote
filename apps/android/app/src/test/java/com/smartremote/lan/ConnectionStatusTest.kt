package com.smartremote.lan

import org.junit.Assert.*
import org.junit.Test

class ConnectionStatusTest {
    @Test fun onlineBetweenCallsAndAfterDecline() {
        fun status(phase: Phase) = ConnectionStatus.current(phase, true, false, true)
        assertEquals(ConnectionStatus.Online, status(Phase.Idle))
        assertEquals(ConnectionStatus.Connecting, status(Phase.Connecting))
        assertEquals(ConnectionStatus.Waiting, status(Phase.Waiting))
        assertEquals(ConnectionStatus.Online, status(Phase.Closing))
        assertEquals(ConnectionStatus.Online, status(Phase.Idle))
        assertNull(ConnectionStatus.current(Phase.Idle, false, false, true))
    }

    @Test fun disablingIdlePresenceDoesNotEndAnActiveConnection() {
        fun status(phase: Phase) = ConnectionStatus.current(phase, true, false, false)
        assertNull(status(Phase.Idle))
        assertEquals(ConnectionStatus.Connecting, status(Phase.Connecting))
        assertEquals(ConnectionStatus.Waiting, status(Phase.Waiting))
        assertEquals(ConnectionStatus.Viewing, status(Phase.Viewing))
        assertNull(status(Phase.Closing))
        assertNull(ConnectionStatus.current(Phase.Idle, false, true, false))
    }

    @Test fun accountReconnectIsSeparateFromResumingDesktop() {
        for (phase in listOf(Phase.Idle, Phase.Resuming)) {
            assertEquals(ConnectionStatus.Recovering, ConnectionStatus.current(phase, false, true, true))
            assertNull(ConnectionStatus.current(phase, false, false, true))
        }
        assertEquals(ConnectionStatus.Returning, ConnectionStatus.current(Phase.Resuming, true, false, true))
    }

    @Test fun presenceIsEnabledByDefaultAndExplicitChoiceSurvivesRestart() {
        val saved = mutableMapOf<String, Any>()
        fun load() = RemotePreferences(saved.toMap()) { key, value ->
            if (value == null) saved.remove(key) else saved[key] = value
        }
        assertTrue(load().keepOnline)
        load().keepOnline = false
        assertFalse(load().keepOnline)
        load().keepOnline = true
        assertTrue(load().keepOnline)
    }

    @Test fun longOutageUsesBoundedFrequencyUntilRecovery() {
        val login = LoginRecovery()
        fun retry() = login.nextDelay(true, true, false, continuous = true)
        assertEquals(listOf(1000L, 3000L, 6000L, 12000L, 16000L), List(5) { retry() })
        repeat(10) { assertEquals(60000L, retry()) }
        assertNull(login.nextDelay(true, true, false, continuous = false))
        login.reset()
        assertEquals(1000L, retry())
    }

    @Test fun backgroundLoginNeverOverridesCredentialOrLogoutDecisions() {
        val login = LoginRecovery()
        assertNull(login.nextDelay(false, true, false, continuous = true))
        assertNull(login.nextDelay(true, false, false, continuous = true))
        assertNull(login.nextDelay(true, true, true, continuous = true))
    }
}
