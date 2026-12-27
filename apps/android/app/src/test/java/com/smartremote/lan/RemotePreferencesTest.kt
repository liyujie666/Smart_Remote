package com.smartremote.lan

import androidx.compose.ui.unit.dp
import org.junit.Assert.*
import org.junit.Test

class RemotePreferencesTest {
    private val stored = mutableMapOf<String, Any>()
    private fun load() = RemotePreferences(stored.toMap()) { key, value ->
        if (value == null) stored.remove(key) else stored[key] = value
    }

    @Test fun pointerAndFitAreDefaultsAndOldKeyboardPreferenceSurvives() {
        stored["landscapeSystem"] = false
        val defaults = load()
        assertFalse(defaults.directLandscape)
        assertFalse(defaults.directPortrait)
        assertTrue(defaults.fit)
        assertTrue(defaults.buttons)
        assertFalse(defaults.muted)
        assertFalse(defaults.paused)
        assertEquals(1080, defaults.limit)
        assertNull(defaults.landscape)
        assertEquals(false, defaults.landscapeSystem)
        assertEquals(1, stored.size)
    }

    @Test fun explicitChoicesSurviveReopeningAndCanBeReversed() {
        load().apply {
            directLandscape = true
            fit = false
            buttons = false
            floating = true
            mini = true
            collapsed = true
            muted = true
            paused = true
            limit = 1440
            landscape = true
            landscapeSystem = true
        }
        load().apply {
            assertTrue(directLandscape)
            assertFalse(directPortrait)
            assertFalse(fit)
            assertFalse(buttons)
            assertTrue(floating)
            assertTrue(mini)
            assertTrue(collapsed)
            assertTrue(muted)
            assertTrue(paused)
            assertEquals(1440, limit)
            assertEquals(true, landscape)
            assertEquals(true, landscapeSystem)
            directLandscape = false
            directPortrait = true
            landscape = null
            fit = true
        }
        load().apply {
            assertFalse(directLandscape)
            assertTrue(directPortrait)
            assertNull(landscape)
            assertTrue(fit)
        }
        stored["limit"] = 0
        assertEquals(1080, load().limit)
    }

    @Test fun wheelAvoidsOnlyActualOverlapAndDoesNotDuplicateBlackBars() {
        val width = 694.dp
        val height = 390.dp
        val insets = mouseInsets(844.dp, width, 32.dp, 0.dp, false)
        assertEquals(MouseInsets(7.dp, 0.dp), insets)
        val keys = mouseKeyLayout(width, height, insets)
        assertEquals(6.dp, keys.wheelEnd)
        assertEquals(width / 2, keys.start + keys.diameter + keys.gap / 2)
        assertEquals(height * .72f, keys.top + keys.diameter / 2)
        assertEquals(MouseInsets(0.dp, 30.dp), mouseInsets(720.dp, 680.dp, 0.dp, 24.dp, true))
        assertEquals(MouseInsets(82.dp, 50.dp), mouseInsets(640.dp, 640.dp, 32.dp, 0.dp, false))
    }

    @Test fun narrowVideoKeepsTheButtonPairClearOfTheWheel() {
        for (size in listOf(96, 168, 215, 360, 650, 1100)) {
            val width = size.dp
            val height = 340.dp
            val insets = mouseInsets(1100.dp, width, 0.dp, 30.dp, false)
            val keys = mouseKeyLayout(width, height, insets)
            assertTrue(keys.start >= insets.start)
            assertTrue(keys.top >= 0.dp && keys.top + keys.diameter <= height)
            assertTrue(keys.start + keys.diameter * 2 + keys.gap < width - keys.wheelEnd - keys.wheelWidth)
        }
    }
}
