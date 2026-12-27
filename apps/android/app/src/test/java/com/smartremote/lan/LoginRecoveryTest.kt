package com.smartremote.lan

import org.junit.Assert.*
import org.junit.Test

class LoginRecoveryTest {
    @Test fun coversPreviousConnectionExpiryThenStops() {
        val recovery = LoginRecovery()
        val waits = generateSequence { recovery.nextDelay(true, true, false) }.take(10).toList()
        assertTrue(waits.size < 10)
        assertTrue(waits.sum() > 35_000)
        assertNull(recovery.nextDelay(true, true, false))
        recovery.reset()
        assertEquals(waits.first(), recovery.nextDelay(true, true, false))
    }

    @Test fun noRetriesAcrossLogoutOptOutOrPermanentFailure() {
        val recovery = LoginRecovery()
        assertNull(recovery.nextDelay(true, true, true))
        assertNull(recovery.nextDelay(true, false, false))
        assertNull(recovery.nextDelay(false, true, false))
    }
}
