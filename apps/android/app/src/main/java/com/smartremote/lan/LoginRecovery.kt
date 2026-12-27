package com.smartremote.lan

// An old socket may still occupy the device on the Hub for its 35s
// heartbeat timeout. Never retry a password, invalid ticket or pin error.
internal class LoginRecovery {
    private val delays = longArrayOf(1000, 3000, 6000, 12000, 16000)
    private var attempt = 0

    fun reset() { attempt = 0 }

    fun nextDelay(retryable: Boolean, remembered: Boolean, loggingOut: Boolean, continuous: Boolean = false): Long? {
        if (!retryable || !remembered || loggingOut) return null
        // Only extend an existing login. A cold start or a rejected credential
        // must never turn into an unlimited sign-in loop.
        return delays.getOrNull(attempt)?.also { attempt++ } ?: if (continuous) 60_000L else null
    }
}
